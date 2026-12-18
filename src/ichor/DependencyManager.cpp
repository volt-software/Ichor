#include <ichor/Assert.h>
#include <algorithm>
#include <thread>
#include <ichor/DependencyManager.h>
#include <array>
#include <ichor/CommunicationChannel.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/dependency_management/InternalService.h>
#include <ichor/dependency_management/InternalServiceLifecycleManager.h>
#include <ichor/Filter.h>
#include <ichor/stl/Any.h>
#include <fmt/format.h>

#if (defined(WIN32) || defined(_WIN32) || defined(__WIN32)) && !defined(__CYGWIN__)
#include <processthreadsapi.h>
#include <fmt/xchar.h>
#endif

constinit std::atomic<uint64_t> Ichor::DependencyManager::_managerIdCounter = 0;
#ifdef ICHOR_ENABLE_INTERNAL_STL_DEBUGGING
std::atomic<uint64_t> Ichor::v1::_rfpCounter = 0;
#endif
// NOLINTNEXTLINE(bugprone-throwing-static-initialization): only allocation failure can throw, which terminates
thread_local Ichor::unordered_set<Ichor::ServiceIdType, Ichor::ServiceIdHash> Ichor::v1::Detail::emptyDependencies{}; // TODO modify ankerl's implementation to have enough constexpr functions to have this be constinit as well.

constinit thread_local Ichor::DependencyManager *Ichor::v1::Detail::_local_dm = nullptr;
constinit thread_local bool Ichor::v1::Detail::_captureCoroutineStackTraces = false;

#ifdef ICHOR_USE_BACKWARD
#include <backward/backward.h>

namespace backward {
    backward::SignalHandling sh;
}
#endif

Ichor::DependencyManager::DependencyManager(IEventQueue &eventQueue) : _eventQueue(eventQueue) {
    if(Ichor::v1::Detail::_local_dm != nullptr) [[unlikely]] {
        ICHOR_EMERGENCY_LOG1(_logger, "This thread already has a manager");
        std::terminate();
    }

    Ichor::v1::Detail::_local_dm = this;

    auto dmlm = std::make_unique<Ichor::v1::Detail::InternalServiceLifecycleManager<DependencyManager>>(this);
    auto qlm = std::make_unique<Ichor::v1::Detail::InternalServiceLifecycleManager<IEventQueue>>(&_eventQueue);
    indexService(*dmlm);
    _services.emplace(dmlm->serviceId(), std::move(dmlm));
    indexService(*qlm);
    _services.emplace(qlm->serviceId(), std::move(qlm));
}

void Ichor::DependencyManager::start() {
    ICHOR_LOG_DEBUG(_logger, "starting dm {}", _id);

    _quitEventReceived = false;
    // start() runs on the manager's thread, which may not be the thread setCoroutineStackTracesEnabled() was called on
    Ichor::v1::Detail::_captureCoroutineStackTraces = _coroutineStackTracesEnabled;
    _started.store(true, std::memory_order_release);

    ICHOR_LOG_TRACE(_logger, "depman {} has {} events", _id, _eventQueue.size());

#if defined(__APPLE__)
    pthread_setname_np(fmt::format("DepMan#{}", _id).c_str());
#endif
#if (defined(WIN32) || defined(_WIN32) || defined(__WIN32)) && !defined(__CYGWIN__)
    SetThreadDescription(GetCurrentThread(), fmt::format(L"DepMan#{}", _id).c_str());
#endif
#if defined(__linux__) || defined(__CYGWIN__)
    pthread_setname_np(pthread_self(), fmt::format("DepMan#{}", _id).c_str());
#endif
}

template <typename Fn>
void Ichor::DependencyManager::forEachInterceptor(uint64_t eventType, uint64_t registeredBefore, Fn &&fn) {
    // By index, looking the interceptors up again after every call: a call can register interceptors, which can move the vector, but it can't
    // remove any. New ones are appended, their ids are higher.
    for(std::size_t i = 0; ; i++) {
        auto const interceptors = _eventInterceptors.find(eventType);
        if(interceptors == _eventInterceptors.end() || i >= interceptors->second.size()) {
            return;
        }
        EventInterceptInfo const &info = *interceptors->second[i];
        if(info.interceptorId >= registeredBefore) {
            return;
        }
        fn(info);
    }
}

bool Ichor::DependencyManager::handleInternalEvent(uint64_t evtType, ProcessEventContext &ctx) {
    // One handler per internal event type, see src/ichor/event_handlers. Anything else is a user event and gets broadcast to its handlers.
    Event &evt = *ctx.evt;
    switch (evtType) {
        case DependencyOnlineEvent::TYPE: handleEvent(static_cast<DependencyOnlineEvent &>(evt), ctx); return true;
        case DependencyOfflineEvent::TYPE: handleEvent(static_cast<DependencyOfflineEvent &>(evt), ctx); return true;
        case DependencyRequestEvent::TYPE: handleEvent(static_cast<DependencyRequestEvent &>(evt), ctx); return true;
        case QuitEvent::TYPE: handleEvent(static_cast<QuitEvent &>(evt), ctx); return true;
        case InsertServiceEvent::TYPE: handleEvent(static_cast<InsertServiceEvent &>(evt), ctx); return true;
        case StopServiceEvent::TYPE: handleEvent(static_cast<StopServiceEvent &>(evt), ctx); return true;
        case StartServiceEvent::TYPE: handleEvent(static_cast<StartServiceEvent &>(evt), ctx); return true;
        case RemoveServiceEvent::TYPE: handleEvent(static_cast<RemoveServiceEvent &>(evt), ctx); return true;
        case UpdatePropertiesEvent::TYPE: handleEvent(static_cast<UpdatePropertiesEvent &>(evt), ctx); return true;
        case UpdateConfigEvent::TYPE: handleEvent(static_cast<UpdateConfigEvent &>(evt), ctx); return true;
        case RemoveEventHandlerEvent::TYPE: handleEvent(static_cast<RemoveEventHandlerEvent &>(evt), ctx); return true;
        case RemoveEventInterceptorEvent::TYPE: handleEvent(static_cast<RemoveEventInterceptorEvent &>(evt), ctx); return true;
        case AddTrackerEvent::TYPE: handleEvent(static_cast<AddTrackerEvent &>(evt), ctx); return true;
        case RemoveTrackerEvent::TYPE: handleEvent(static_cast<RemoveTrackerEvent &>(evt), ctx); return true;
        case ContinuableEvent::TYPE: handleEvent(static_cast<ContinuableEvent &>(evt), ctx); return true;
        case ContinuableStartEvent::TYPE: handleEvent(static_cast<ContinuableStartEvent &>(evt), ctx); return true;
        case RunFunctionEvent::TYPE: handleEvent(static_cast<RunFunctionEvent &>(evt), ctx); return true;
        case RunFunctionEventAsync::TYPE: handleEvent(static_cast<RunFunctionEventAsync &>(evt), ctx); return true;
        default: return false;
    }
}

void Ichor::DependencyManager::processEvent(std::unique_ptr<Event> &uniqueEvt) {
    if(_quitDone) [[unlikely]] {
        return;
    }
    // when this event needs to be stored in _scopedEvents, we move uniqueEvt and then re-assign evt.
    Event *evt = uniqueEvt.get();
    if(_logger != nullptr && _logger->getLogLevel() == LogLevel::LOG_TRACE) {
        auto const svcIt = _services.find(evt->originatingService);
        std::string_view svcName = "UNKNOWN";
        if(svcIt != _services.end()) {
            svcName = svcIt->second->implementationName();
        }
        ICHOR_LOG_TRACE(_logger, "depMgr {} evt id {} type {} has {} prio from {}", getId(), evt->id, evt->get_name(), evt->priority, svcName);
    }

    bool allowProcessing = true;
    uint64_t handlerAmount = 1; // for the non-default case below, the DepMan handles the event
    auto evtType = evt->get_type();

    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if(evtType == 0) [[unlikely]] {
            ICHOR_EMERGENCY_LOG2(_logger, "evt {} has a type of 0, did you forget to override the get_id function?\n", evt->get_name());
            std::terminate();
        }
    }

    // Interceptors registered while this event is processed get the next one
    uint64_t const interceptorsBefore = _intercepterIdCounter;
    auto const preIntercept = [evt, &allowProcessing](EventInterceptInfo const &info) {
        if (!info.preIntercept(*evt)) {
            allowProcessing = false;
        }
    };
    // Usually there are none
    bool const intercepted = !_eventInterceptors.empty();
    if(intercepted) {
        forEachInterceptor(0, interceptorsBefore, preIntercept);
        forEachInterceptor(evtType, interceptorsBefore, preIntercept);
    }

    {
        ProcessEventContext ctx{.uniqueEvt = uniqueEvt, .evt = evt};
        // Interceptors only observe internal events: Ichor's bookkeeping relies on all of them being handled
        if(handleInternalEvent(evtType, ctx)) {
            allowProcessing = true;
        } else if(allowProcessing) {
            INTERNAL_DEBUG("{} {} {}", evt->get_name(), evt->id, evt->priority);
            auto ret = broadcastEvent(uniqueEvt);
            handlerAmount = ret.first;
            ctx.evt = ret.second;
        }
        // handlers that took ownership of uniqueEvt repoint ctx.evt to where the event lives now
        evt = ctx.evt;
    }

    // After quitting, the services of the interceptors are gone
    if(intercepted && !_quitDone) {
        auto const postIntercept = [evt, processed = allowProcessing && handlerAmount > 0](EventInterceptInfo const &info) {
            info.postIntercept(*evt, processed);
        };
        forEachInterceptor(0, interceptorsBefore, postIntercept);
        forEachInterceptor(evtType, interceptorsBefore, postIntercept);
    }

    if(uniqueEvt) {
        // NOLINTNEXTLINE(bugprone-use-after-move): a moved-from unique_ptr is null, which the if checks
        handleEventCompletion(*uniqueEvt);
    }
}

void Ichor::DependencyManager::stop() {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (Ichor::v1::Detail::_local_dm != nullptr && this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    for(auto &[key, manager] : _services) {
        if(manager->getServiceState() != ServiceState::ACTIVE) {
            continue;
        }

        auto stopGen = manager->stop();
        auto _ = stopGen.begin();
    }

    clearServices();

    if(_communicationChannel != nullptr) {
        _communicationChannel->removeManager(this);
    }

    _started.store(false, std::memory_order_release);
    Ichor::v1::Detail::_local_dm = nullptr;
    Ichor::v1::Detail::_captureCoroutineStackTraces = false;
}

void Ichor::DependencyManager::setCoroutineStackTracesEnabled(bool enabled) noexcept {
    ICHOR_ASSERT(!_started.load(std::memory_order_acquire) || this == Ichor::v1::Detail::_local_dm, "setCoroutineStackTracesEnabled() called on another thread than the one manager {} runs on", _id);

    _coroutineStackTracesEnabled = enabled;
    if(this == Ichor::v1::Detail::_local_dm) {
        Ichor::v1::Detail::_captureCoroutineStackTraces = enabled;
    }
}

void Ichor::DependencyManager::addInternalServiceManager(std::unique_ptr<ILifecycleManager> svc) {
    indexService(*svc);
    _services.emplace(svc->serviceId(), std::move(svc));
}

namespace {
    [[nodiscard]] uint64_t mixKeys(uint64_t a, uint64_t b) noexcept {
        return ankerl::unordered_dense::detail::wyhash::mix(a, b);
    }

    /// The key of the providers of interfaceHash whose label key holds a value of type typeHash with hash valueHash
    [[nodiscard]] uint64_t selectedLabelKey(uint64_t interfaceHash, std::string_view key, uint64_t typeHash, uint64_t valueHash) noexcept {
        return mixKeys(mixKeys(mixKeys(interfaceHash, ankerl::unordered_dense::hash<std::string_view>{}(key)), typeHash), valueHash);
    }

    /// The key of the requests that select provider id
    [[nodiscard]] uint64_t selectedIdKey(Ichor::ServiceIdType id) noexcept {
        return mixKeys(0x5e1ec7ed5e1ec7edULL, id.value);
    }

    /// Where the requests of a registration with a non-empty Select are indexed
    [[nodiscard]] uint64_t selectKey(uint64_t interfaceHash, Ichor::Select const &select) noexcept {
        if(auto const id = select.selectedServiceId(); id) {
            return selectedIdKey(*id);
        }
        auto const &label = select.labels().front();
        return selectedLabelKey(interfaceHash, label.key, label.typeHash, label.hash(label.value));
    }

    template <typename Map>
    void eraseFromIndex(Map &index, uint64_t key, Ichor::ServiceIdType svcId) {
        if(auto const entries = index.find(key); entries != index.end()) {
            entries->second.erase(svcId);
            if(entries->second.empty()) {
                index.erase(entries);
            }
        }
    }
}

template <typename Fn>
void Ichor::DependencyManager::forEachSelectedLabelKey(ILifecycleManager const &mgr, Fn &&fn) const {
    // Without requests selecting on labels
    if(_selectedLabelsByInterface.empty()) {
        return;
    }
    auto const &labels = mgr.getMeta().labels();
    if(labels.empty()) {
        return;
    }
    for(auto const &intf : mgr.getInterfaces()) {
        auto const selected = _selectedLabelsByInterface.find(intf.interfaceNameHash);
        if(selected == _selectedLabelsByInterface.end()) {
            continue;
        }
        for(auto const &label : selected->second) {
            auto const value = labels.find(label.key);
            if(value != labels.end() && value->second.type_hash() == label.typeHash) {
                fn(selectedLabelKey(intf.interfaceNameHash, label.key, label.typeHash, label.hash(value->second)));
            }
        }
    }
}

void Ichor::DependencyManager::addSelectedLabel(uint64_t interfaceHash, Select::Label const &label) {
    auto &selected = _selectedLabelsByInterface[interfaceHash];
    if(std::ranges::any_of(selected, [&label](SelectedLabel const &other) { return other.key == label.key && other.typeHash == label.typeHash; })) {
        return;
    }
    selected.push_back(SelectedLabel{.key = label.key, .typeHash = label.typeHash, .hash = label.hash});

    // The providers inserted before the first request selecting on it
    auto const providers = _providersByInterface.find(interfaceHash);
    if(providers == _providersByInterface.end()) {
        return;
    }
    for(auto const id : providers->second) {
        auto const provider = _services.find(id);
        if(provider == _services.end()) {
            continue;
        }
        auto const &labels = provider->second->getMeta().labels();
        auto const value = labels.find(label.key);
        if(value != labels.end() && value->second.type_hash() == label.typeHash) {
            _providersBySelectedLabel[selectedLabelKey(interfaceHash, label.key, label.typeHash, label.hash(value->second))].insert(id);
        }
    }
}

void Ichor::DependencyManager::indexService(ILifecycleManager const &mgr) {
    auto const svcId = mgr.serviceId();

    if(!mgr.getInterfaces().empty()) {
        auto binding = _bindings.find(svcId);
        if(binding == _bindings.end()) {
            auto const *filter = mgr.getMeta().filter();
            if(auto const onlyFor = filter == nullptr ? tl::optional<ServiceIdType>{} : filter->onlyMatchingServiceId(); onlyFor) {
                binding = _bindings.emplace(svcId, Binding{.requesters = {*onlyFor}}).first;
            }
        }

        if(binding != _bindings.end()) {
            for(auto const requester : binding->second.requesters) {
                _providersForService[requester].push_back(svcId);
            }
        } else {
            for(auto const &intf : mgr.getInterfaces()) {
                _providersByInterface[intf.interfaceNameHash].insert(svcId);
            }
            forEachSelectedLabelKey(mgr, [this, svcId](uint64_t key) {
                _providersBySelectedLabel[key].insert(svcId);
            });
        }
    }

    if(auto const *registry = mgr.getDependencyRegistry(); registry != nullptr) {
        registry->freeze();
        for(auto const &[interfaceHash, registration] : registry->_registrations) {
            auto const &select = std::get<Select>(registration);
            if(select.empty()) {
                _dependentsByInterface[interfaceHash].insert(svcId);
                continue;
            }
            if(!select.selectedServiceId()) {
                addSelectedLabel(interfaceHash, select.labels().front());
            }
            _selectingDependents[selectKey(interfaceHash, select)].insert(svcId);
            _selectingDependentsByInterface[interfaceHash].insert(svcId);
        }
    }
}

void Ichor::DependencyManager::unindexService(ILifecycleManager const &mgr) {
    auto const svcId = mgr.serviceId();

    if(auto const binding = _bindings.find(svcId); binding != _bindings.end()) {
        for(auto const requester : binding->second.requesters) {
            if(auto const providers = _providersForService.find(requester); providers != _providersForService.end()) {
                std::erase(providers->second, svcId);
                if(providers->second.empty()) {
                    _providersForService.erase(providers);
                }
            }
        }
        if(binding->second.factory != nullptr) {
            binding->second.factory->forget(svcId);
        }
        _bindings.erase(binding);
    } else {
        for(auto const &intf : mgr.getInterfaces()) {
            eraseFromIndex(_providersByInterface, intf.interfaceNameHash, svcId);
        }
        // _selectedLabelsByInterface only grows: the same keys as when it was indexed, plus those it was added under later
        forEachSelectedLabelKey(mgr, [this, svcId](uint64_t key) {
            eraseFromIndex(_providersBySelectedLabel, key, svcId);
        });
    }

    if(auto const *registry = mgr.getDependencyRegistry(); registry != nullptr) {
        for(auto const &[interfaceHash, registration] : registry->_registrations) {
            auto const &select = std::get<Select>(registration);
            if(select.empty()) {
                eraseFromIndex(_dependentsByInterface, interfaceHash, svcId);
                continue;
            }
            eraseFromIndex(_selectingDependents, selectKey(interfaceHash, select), svcId);
            eraseFromIndex(_selectingDependentsByInterface, interfaceHash, svcId);
        }
    }
    // The bound services offered to it were unbound from it when it was removed, see unbindRemovedRequester()
}

void Ichor::DependencyManager::clearServices() noexcept {
    _services.clear();
    _providersByInterface.clear();
    _providersForService.clear();
    _bindings.clear();
    _dependentsByInterface.clear();
    _selectedLabelsByInterface.clear();
    _providersBySelectedLabel.clear();
    _selectingDependents.clear();
    _selectingDependentsByInterface.clear();
}

void Ichor::DependencyManager::bindNewService(ServiceIdType svcId, ServiceIdType requester, v1::Detail::IFactoryState *factory, ServiceIdType owner) {
    ICHOR_ASSERT(!_services.contains(svcId) && !_bindings.contains(svcId), "service {} was bound to {} after it was inserted or bound to another service. A factory has to return the id of a service it just created.", svcId, requester);

    _bindings.emplace(svcId, Binding{.requesters = {requester}, .factory = factory, .owner = owner, .removeWithRequesters = true});
}

void Ichor::DependencyManager::bindToAnotherRequester(ServiceIdType svcId, ServiceIdType requester, uint64_t priority) {
    auto const binding = _bindings.find(svcId);
    ICHOR_ASSERT(binding != _bindings.end(), "service {} isn't bound to any service", svcId);

    if(std::ranges::find(binding->second.requesters, requester) != binding->second.requesters.end()) {
        return;
    }
    binding->second.requesters.push_back(requester);

    auto const providerIt = _services.find(svcId);
    if(providerIt == _services.end()) {
        // Not inserted yet, indexService() adds it for all its requesters
        return;
    }
    _providersForService[requester].push_back(svcId);

    if(providerIt->second->getServiceState() != ServiceState::ACTIVE) {
        // Its DependencyOnlineEvent offers it to all its requesters
        return;
    }

    auto const requesterIt = _services.find(requester);
    if(requesterIt == _services.end()) {
        // Not inserted yet, its InsertServiceEvent finds svcId in _providersForService
        return;
    }
    auto &requesterMgr = *requesterIt->second;

    auto const startBehaviour = requesterMgr.dependencyOnline(providerIt->second.get());
    INTERNAL_DEBUG("bindToAnotherRequester {}:{} injected into {}:{} startBehaviour {}", svcId, providerIt->second->implementationName(), requester, requesterMgr.implementationName(), startBehaviour);
    if(startBehaviour != StartBehaviour::DONE) {
        startAfterDependencyOnline(requesterMgr, priority);
    }
}

void Ichor::DependencyManager::unbindRemovedRequester(ServiceIdType requester) {
    auto const providers = _providersForService.find(requester);
    if(providers == _providersForService.end()) {
        return;
    }
    auto const ids = std::move(providers->second);
    _providersForService.erase(providers);

    for(auto const svcId : ids) {
        auto const binding = _bindings.find(svcId);
        if(binding == _bindings.end()) {
            continue;
        }
        std::erase(binding->second.requesters, requester);

        if(binding->second.requesters.empty() && binding->second.removeWithRequesters) {
            INTERNAL_DEBUG("unbindRemovedRequester {} was the last requester of {}, removing it", requester, svcId);
            removeBoundService(binding->second, svcId);
        }
    }
}

void Ichor::DependencyManager::removeBoundService(Binding &binding, ServiceIdType svcId) {
    if(binding.removing) {
        return;
    }
    binding.removing = true;
    // A next request for its key gets a new one
    if(binding.factory != nullptr) {
        binding.factory->forget(svcId);
        binding.factory = nullptr;
    }

    if(_quitEventReceived) {
        return;
    }

    auto const svcIt = _services.find(svcId);
    if(svcIt != _services.end() && svcIt->second->getServiceState() == ServiceState::INSTALLED) {
        // Stopping an INSTALLED service doesn't remove it
        _eventQueue.pushPrioritisedEvent<RemoveServiceEvent>(svcId, INTERNAL_DEPENDENCY_EVENT_PRIORITY, svcId);
    } else {
        // Also when it isn't inserted yet: its InsertServiceEvent comes first
        _eventQueue.pushPrioritisedEvent<StopServiceEvent>(svcId, INTERNAL_DEPENDENCY_EVENT_PRIORITY, svcId, true, StopReason::AUTOMATIC);
    }
}

void Ichor::DependencyManager::handleFactoryRequest(DependencyTrackerInfo const &tracker, ServiceIdType requester, uint64_t priority, Dependency const &dependency, tl::optional<v1::NeverNull<Properties const *>> properties) {
    // The requester can still be on its way to being inserted: the IOUringQueue doesn't always handle events in the order they were pushed
    if(_quitEventReceived) {
        return;
    }
    // From its start() (STARTING, then INJECTING until its DependencyOnlineEvent) until it stops
    if(auto const factoryIt = _services.find(tracker.svcId); factoryIt == _services.end() || factoryIt->second->getServiceState() < ServiceState::INJECTING || factoryIt->second->getServiceState() > ServiceState::ACTIVE) {
        return;
    }

    auto const child = tracker.factory->childFor(FactoryRequest{.requester = requester, .priority = priority, .dependency = dependency, .properties = properties});

    if(!child) {
        INTERNAL_DEBUG("factory {} declined the request of {} for {}", tracker.svcId, requester, dependency.getInterfaceName());
        return;
    }

    INTERNAL_DEBUG("factory {} serves {} for {} with {} created {}", tracker.svcId, requester, dependency.getInterfaceName(), child->id, child->created);

    if(child->created) {
        bindNewService(child->id, requester, tracker.factory.get(), tracker.svcId);
    } else {
        bindToAnotherRequester(child->id, requester, priority);
    }
}

void Ichor::DependencyManager::addDependencyTracker(DependencyTrackerKey key, DependencyTrackerInfo &&info) {
    auto const trackers = _dependencyRequestTrackers.find(key);

    if(trackers == _dependencyRequestTrackers.end()) {
        std::vector<DependencyTrackerInfo> v{};
        v.emplace_back(std::move(info));
        _dependencyRequestTrackers.emplace(key, std::move(v));
    } else {
        trackers->second.emplace_back(std::move(info));
    }
}

void Ichor::DependencyManager::eraseDependencyTrackers(ServiceIdType svcId, tl::optional<uint64_t> interfaceHash) {
    auto const eraseFrom = [this, svcId](std::vector<DependencyTrackerInfo> &trackers) {
        std::erase_if(trackers, [this, svcId](DependencyTrackerInfo const &info) {
            if(info.svcId != svcId) {
                return false;
            }
            if(info.factory != nullptr) {
                for(auto &[boundId, binding] : _bindings) {
                    if(binding.factory == info.factory.get()) {
                        INTERNAL_DEBUG("factory of {} goes away, removing {}", svcId, boundId);
                        removeBoundService(binding, boundId);
                    }
                }
            }
            return true;
        });
    };

    if(interfaceHash) {
        if(auto const trackers = _dependencyRequestTrackers.find(*interfaceHash); trackers != _dependencyRequestTrackers.end()) {
            eraseFrom(trackers->second);
            if(trackers->second.empty()) {
                _dependencyRequestTrackers.erase(trackers);
            }
        }
        return;
    }

    for(auto trackers = _dependencyRequestTrackers.begin(); trackers != _dependencyRequestTrackers.end(); ) {
        eraseFrom(trackers->second);
        if(trackers->second.empty()) {
            trackers = _dependencyRequestTrackers.erase(trackers);
        } else {
            ++trackers;
        }
    }
}

void Ichor::DependencyManager::addServiceTo(ServiceIdType svcId, std::vector<ServiceEntry*> &entries) {
    if(auto const svcIt = _services.find(svcId); svcIt != _services.end()) {
        entries.push_back(&*svcIt);
    }
}

void Ichor::DependencyManager::inServicesOrder(std::vector<ServiceEntry*> &entries) noexcept {
    // In the order of _services: they used to be visited by looping over it, which decides which provider fills a dependency that takes
    // only one. Its values are contiguous (see the static_assert next to it), so that is the order of their addresses. A factory's provider
    // has only one, which needs neither sorting nor deduplicating.
    if(entries.size() > 1) {
        std::ranges::sort(entries, std::less<>{});
        auto const duplicates = std::ranges::unique(entries);
        entries.erase(duplicates.begin(), duplicates.end());
    }
}

std::vector<Ichor::DependencyManager::ServiceEntry*> Ichor::DependencyManager::activeProvidersFor(ILifecycleManager const &mgr, bool onlyMissing) {
    std::vector<ServiceEntry*> ret;

    auto const add = [this, &ret](ServiceIdType id) {
        // not those that are about to go offline either
        if(auto const svcIt = _services.find(id); svcIt != _services.end() && svcIt->second->getServiceState() == ServiceState::ACTIVE && !_pendingDependencyOfflines.contains(id)) {
            ret.push_back(&*svcIt);
        }
    };
    auto const addAll = [&add](auto const &index, uint64_t key) {
        if(auto const providers = index.find(key); providers != index.end()) {
            for(auto const id : providers->second) {
                add(id);
            }
        }
    };

    if(auto const *registry = mgr.getDependencyRegistry(); registry != nullptr) {
        for(auto const &[interfaceHash, registration] : registry->_registrations) {
            if(onlyMissing && !missesItsProvider(std::get<Dependency>(registration))) {
                continue;
            }
            auto const &select = std::get<Select>(registration);
            if(select.empty()) {
                addAll(_providersByInterface, interfaceHash);
            } else if(auto const id = select.selectedServiceId(); id) {
                // Unless it is bound to others, then it is in _providersForService
                if(!_bindings.contains(*id)) {
                    add(*id);
                }
            } else {
                addAll(_providersBySelectedLabel, selectKey(interfaceHash, select));
            }
        }
    }
    if(auto const providers = _providersForService.find(mgr.serviceId()); providers != _providersForService.end()) {
        for(auto const id : providers->second) {
            add(id);
        }
    }

    inServicesOrder(ret);
    return ret;
}

std::vector<Ichor::DependencyManager::ServiceEntry*> Ichor::DependencyManager::possibleDependentsOf(ILifecycleManager const &mgr) {
    std::vector<ServiceEntry*> ret;

    if(auto const binding = _bindings.find(mgr.serviceId()); binding != _bindings.end()) {
        for(auto const id : binding->second.requesters) {
            addServiceTo(id, ret);
        }
        return ret;
    }

    auto const addAll = [this, &ret](auto const &index, uint64_t key) {
        if(auto const dependents = index.find(key); dependents != index.end()) {
            for(auto const id : dependents->second) {
                addServiceTo(id, ret);
            }
        }
    };

    for(auto const &intf : mgr.getInterfaces()) {
        addAll(_dependentsByInterface, intf.interfaceNameHash);
    }
    if(!_selectingDependents.empty()) {
        addAll(_selectingDependents, selectedIdKey(mgr.serviceId()));
        forEachSelectedLabelKey(mgr, [this, &addAll](uint64_t key) {
            addAll(_selectingDependents, key);
        });
    }

    inServicesOrder(ret);
    return ret;
}

std::vector<Ichor::DependencyManager::ServiceEntry*> Ichor::DependencyManager::servicesRequesting(uint64_t interfaceHash) {
    std::vector<ServiceEntry*> ret;
    for(auto const *index : {&_dependentsByInterface, &_selectingDependentsByInterface}) {
        if(auto const dependents = index->find(interfaceHash); dependents != index->end()) {
            for(auto const id : dependents->second) {
                addServiceTo(id, ret);
            }
        }
    }
    inServicesOrder(ret);
    return ret;
}

void Ichor::DependencyManager::clearServiceRegistrations(ServiceIdType svcId) {

    eraseDependencyTrackers(svcId, {});

    for(auto callbacks = _eventCallbacks.begin(); callbacks != _eventCallbacks.end(); ) {
        std::erase_if(callbacks->second, [&svcId](std::unique_ptr<EventCallbackInfo> const &info) {
            return info->listeningServiceId == svcId;
        });
        if(callbacks->second.empty()) {
            callbacks = _eventCallbacks.erase(callbacks);
        } else {
            ++callbacks;
        }
    }

    for(auto interceptors = _eventInterceptors.begin(); interceptors != _eventInterceptors.end(); ) {
        std::erase_if(interceptors->second, [&svcId](std::unique_ptr<EventInterceptInfo> const &info) {
            return info->listeningServiceId == svcId;
        });
        if(interceptors->second.empty()) {
            interceptors = _eventInterceptors.erase(interceptors);
        } else {
            ++interceptors;
        }
    }
    INTERNAL_DEBUG("cleared registrations for {}", svcId);
}

namespace {
    /// The services that the event of a parked coroutine is about: none of them may be removed while the coroutine exists
    struct ServicesOfEvent final {
        std::array<Ichor::ServiceIdType, 2> ids{};
        uint8_t count{};

        [[nodiscard]] bool contains(Ichor::ServiceIdType svcId) const noexcept {
            return std::find(ids.begin(), ids.begin() + count, svcId) != ids.begin() + count;
        }
    };

    /// A service can be in there twice, counting and uncounting go through the same list
    [[nodiscard]] ServicesOfEvent servicesOfParkedEvent(Ichor::Event const &evt) noexcept {
        switch(evt.get_type()) {
            case Ichor::StartServiceEvent::TYPE: {
                auto const &startEvt = static_cast<Ichor::StartServiceEvent const &>(evt);
                return ServicesOfEvent{.ids = {startEvt.originatingService, startEvt.serviceId}, .count = 2};
            }
            case Ichor::ContinuableDependencyOfflineEvent::TYPE:
                return ServicesOfEvent{.ids = {static_cast<Ichor::ContinuableDependencyOfflineEvent const &>(evt).originatingOfflineServiceId}, .count = 1};
            case Ichor::DependencyOfflineEvent::TYPE:
            case Ichor::StopServiceEvent::TYPE:
                return ServicesOfEvent{};
            default:
                return ServicesOfEvent{.ids = {evt.originatingService}, .count = 1};
        }
    }
}

void Ichor::DependencyManager::removeInternalService(ServiceIdType svcId) {
    auto const svcIt = _services.find(svcId);
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (svcIt == _services.end()) [[unlikely]] {
            ICHOR_EMERGENCY_LOG2(_logger, "Couldn't remove service with id {}. Please file a bug.", svcId);
            std::terminate();
        }

        auto &dependencies = svcIt->second->getDependencies();
        auto &dependees = svcIt->second->getDependees();

        if(!dependees.empty()) {
            ICHOR_EMERGENCY_LOG2(_logger, "Service {}:{} has dependees remaining. Please file a bug.", svcId, svcIt->second->implementationName());
            std::terminate();
        }
        if(!dependencies.empty()) {
            ICHOR_EMERGENCY_LOG2(_logger, "Service {}:{} has dependencies remaining. Please file a bug.", svcId, svcIt->second->implementationName());
            std::terminate();
        }

        // A coroutine whose event is about this service, kept up to date by addScopedGenerator() and removeScopedGenerator()
        if(auto const countsIt = _coroutineCounts.find(svcId); countsIt != _coroutineCounts.end() && countsIt->second.about != 0) [[unlikely]] {
            auto const existingCoroutineEvent = std::ranges::find_if(_scopedGenerators, [svcId](const std::pair<uint64_t, ScopedGenerator> &t) {
                return servicesOfParkedEvent(*t.second.event).contains(svcId);
            });
            ICHOR_EMERGENCY_LOG2(_logger, "service {}:{} is removed while coroutine for evt {} of service {} exists", svcId, svcIt->second->implementationName(),
                                 existingCoroutineEvent != _scopedGenerators.end() ? existingCoroutineEvent->second.event->get_name() : std::string_view{"unknown"},
                                 existingCoroutineEvent != _scopedGenerators.end() ? existingCoroutineEvent->second.event->originatingService : ServiceIdType{0});
            std::terminate();
        }
    }

    // Before the DependencyUndoRequestEvents: their trackers can't get the services created for svcId offered to them anymore
    unbindRemovedRequester(svcId);

    auto depReg = svcIt->second->getDependencyRegistry();
    if(depReg != nullptr) {
        // The interceptors of DependencyUndoRequestEvent, not those of the event being processed
        uint64_t const interceptorsBefore = _intercepterIdCounter;
        for(auto &dep : *depReg) {
            // this looks a lot like processEvent(), but because calling processEvent() directly would cause a lot of overhead, duplicate part of it.
            v1::ReferenceCountedPointer<DependencyUndoRequestEvent> depUndoReqEvt = v1::make_reference_counted<DependencyUndoRequestEvent>(_eventQueue.getNextEventId(), svcId, INTERNAL_DEPENDENCY_EVENT_PRIORITY, std::get<Dependency>(dep.second), std::get<tl::optional<Properties>>(dep.second));

            uint64_t handlerAmount = 0;

            auto const preIntercept = [&depUndoReqEvt](EventInterceptInfo const &info) {
                info.preIntercept(*depUndoReqEvt);
            };
            forEachInterceptor(0, interceptorsBefore, preIntercept);
            forEachInterceptor(DependencyUndoRequestEvent::TYPE, interceptorsBefore, preIntercept);

            auto const trackers = _dependencyRequestTrackers.find(depUndoReqEvt->dependency.interfaceNameHash);
            if (trackers != end(_dependencyRequestTrackers)) {
                for (DependencyTrackerInfo const &info : trackers->second) {
                    // The services a factory created are unbound below
                    if(info.factory != nullptr) {
                        handlerAmount++;
                        continue;
                    }

                    auto trackingSvc = _services.find(info.svcId);

                    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                        if(trackingSvc == _services.end()) [[unlikely]] {
                            ICHOR_EMERGENCY_LOG2(_logger, "Failed to find service {} tracking DependencyUndoRequestEvent", info.svcId);
                            std::terminate();
                        }
                    }

                    if(trackingSvc->second->getServiceState() >= ServiceState::UNINJECTING || trackingSvc->second->getServiceState() <= ServiceState::INSTALLED) {
                        INTERNAL_DEBUG("DependencyUndoRequestEvent for {} skipping tracker {}:{} status {}", svcId, info.svcId, trackingSvc->second->implementationName(), trackingSvc->second->getServiceState());
                        continue;
                    }

                    // fmt::println("DependencyUndoRequestEvent for {} tracker {}:{}", svcId, info.svcId, trackingSvc->second->implementationName());
                    INTERNAL_DEBUG("DependencyUndoRequestEvent tracker {}", info.svcId);
                    auto gen = info.untrackFunc(*depUndoReqEvt);
                    gen.set_service_id(info.svcId);
                    gen.set_priority(depUndoReqEvt->priority);
                    auto it = gen.begin();

                    if(!it.get_finished()) {
                        INTERNAL_DEBUG("DependencyUndoRequestEvent !finished for {} tracker {}:{}", svcId, info.svcId, trackingSvc->second->implementationName());
                        addScopedGenerator(it.get_promise_id(), ScopedGenerator{std::make_unique<AsyncGenerator<IchorBehaviour>>(std::move(gen)), v1::make_reference_counted<DependencyUndoRequestEvent>(_eventQueue.getNextEventId(), info.svcId, INTERNAL_DEPENDENCY_EVENT_PRIORITY, std::get<Dependency>(dep.second), std::get<tl::optional<Properties>>(dep.second), depUndoReqEvt)});
                        // _scopedEvents.emplace(it.get_promise_id(), v1::make_reference_counted<DependencyUndoRequestEvent>(_eventQueue.getNextEventId(), info.svcId, INTERNAL_DEPENDENCY_EVENT_PRIORITY, std::get<Dependency>(dep.second), std::get<tl::optional<Properties>>(dep.second), depUndoReqEvt));
                        // _scopedEvents.emplace(it.get_promise_id(), depUndoReqEvt);
                    }

                    handlerAmount++;
                }
            }

            auto const postIntercept = [&depUndoReqEvt, handlerAmount](EventInterceptInfo const &info) {
                info.postIntercept(*depUndoReqEvt, handlerAmount > 0);
            };
            forEachInterceptor(0, interceptorsBefore, postIntercept);
            forEachInterceptor(DependencyUndoRequestEvent::TYPE, interceptorsBefore, postIntercept);
        }
    }


    eraseDependencyTrackers(svcId, {});

    // fmt::println("Removed {}:{}", svcId, svcIt->second->implementationName());
    INTERNAL_DEBUG("Removed {}:{}", svcId, svcIt->second->implementationName());
    unindexService(*svcIt->second);
    _services.erase(svcIt);
    _manuallyStoppedServices.erase(svcId);
    _lostProvidersWhileStopping.erase(svcId);
    // No coroutine is about a removed service (see the check above), but its own stop() can still be parked: then removeScopedGenerator()
    // erases its counts once that finishes
    if(auto const countsIt = _coroutineCounts.find(svcId); countsIt != _coroutineCounts.end() && countsIt->second.owned == 0 && countsIt->second.about == 0) {
        _coroutineCounts.erase(countsIt);
    }
}

bool Ichor::DependencyManager::existingCoroutineFor(ServiceIdType serviceId) const noexcept {
    auto const countsIt = _coroutineCounts.find(serviceId);
    bool const existing = countsIt != _coroutineCounts.end() && countsIt->second.owned != 0;

    if constexpr (DO_INTERNAL_DEBUG) {
        if(existing) {
            INTERNAL_DEBUG("existingGenerator {} count {}", serviceId, countsIt->second.owned);
        }
    }

    return existing;
}

Ichor::DependencyManager::ScopedGenerator &Ichor::DependencyManager::addScopedGenerator(uint64_t promiseId, ScopedGenerator &&scopedGenerator) {
    auto const svcId = scopedGenerator.generator->get_service_id();
    auto [it, inserted] = _scopedGenerators.emplace(promiseId, std::move(scopedGenerator));
    ICHOR_ASSERT(inserted, "promise {} of service {} is already parked", promiseId, svcId);
    auto &scoped = it->second;

    // Inserting into _coroutineCounts can move its entries, so svcId's entry first and the other services after
    auto &counts = _coroutineCounts[svcId];
    counts.owned++;
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        auto const services = servicesOfParkedEvent(*scoped.event);
        for(uint8_t i = 0; i < services.count; i++) {
            if(services.ids[i] == svcId) {
                counts.about++;
            }
        }
        for(uint8_t i = 0; i < services.count; i++) {
            if(services.ids[i] != svcId) {
                _coroutineCounts[services.ids[i]].about++;
            }
        }
    }
    return scoped;
}

bool Ichor::DependencyManager::removeScopedGenerator(uint64_t promiseId, ServiceIdType svcId) {
    auto const genIt = _scopedGenerators.find(promiseId);
    ICHOR_ASSERT(genIt != _scopedGenerators.end(), "promise {} of service {} isn't parked", promiseId, svcId);

    // The counts of a service that was removed are only kept for as long as they are needed
    auto const eraseCountsOfRemovedService = [this](decltype(_coroutineCounts)::iterator const &countsIt) {
        if(countsIt->second.owned == 0 && countsIt->second.about == 0 && !_services.contains(countsIt->first)) {
            _coroutineCounts.erase(countsIt);
        }
    };

    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        auto const services = servicesOfParkedEvent(*genIt->second.event);
        for(uint8_t i = 0; i < services.count; i++) {
            auto const aboutIt = _coroutineCounts.find(services.ids[i]);
            ICHOR_ASSERT(aboutIt != _coroutineCounts.end() && aboutIt->second.about != 0, "promise {} is about service {} but wasn't counted", promiseId, services.ids[i]);
            aboutIt->second.about--;
            eraseCountsOfRemovedService(aboutIt);
        }
    }
    _scopedGenerators.erase(genIt);

    auto const countsIt = _coroutineCounts.find(svcId);
    ICHOR_ASSERT(countsIt != _coroutineCounts.end() && countsIt->second.owned != 0, "promise {} of service {} wasn't counted", promiseId, svcId);
    bool const lastOfService = --countsIt->second.owned == 0;
    eraseCountsOfRemovedService(countsIt);
    return lastOfService;
}

uint64_t Ichor::DependencyManager::getCoroutineCountsSize() const noexcept {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }
    return _coroutineCounts.size();
}

Ichor::AsyncManualResetEvent *Ichor::DependencyManager::coalescedEventWaiter(ServiceIdType svcId, uint64_t eventType) {
    auto const indexIt = _eventWaitersByService.find(EventWaiterKey{.serviceId = svcId, .eventType = eventType});
    if(indexIt == _eventWaitersByService.end()) {
        return nullptr;
    }

    auto const waiterIt = _eventWaiters.find(indexIt->second.eventId);
    ICHOR_ASSERT(waiterIt != _eventWaiters.end(), "event {} of service {} is indexed but has no waiters", indexIt->second.eventId, svcId);
    return waiterIt->second.events.emplace_back(eventType, std::make_unique<AsyncManualResetEvent>()).second.get();
}

Ichor::AsyncManualResetEvent &Ichor::DependencyManager::addEventWaiter(uint64_t eventId, ServiceIdType svcId, uint64_t eventType) {
    auto [it, inserted] = _eventWaiters.emplace(eventId, EventWaiter(svcId, eventType));
    ICHOR_ASSERT(inserted, "event {} of service {} already has waiters", eventId, svcId);
    auto const indexIt = _eventWaitersByService.try_emplace(EventWaiterKey{.serviceId = svcId, .eventType = eventType}, EventWaitersOfService{.eventId = eventId, .count = 0}).first;
    indexIt->second.count++;
    return *it->second.events.front().second;
}

Ichor::Task<void> Ichor::DependencyManager::waitForService(ServiceIdType serviceId, uint64_t eventType) noexcept {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    auto const it = _dependencyWaiters.find(serviceId);
    if(it != _dependencyWaiters.end()) {
        auto &waiter = it->second.events.emplace_back(eventType, std::make_unique<AsyncManualResetEvent>());
        INTERNAL_DEBUG("waitForService {} {} {}", serviceId, eventType, it->second.events.size());
        co_await *waiter.second;
        co_return;
    }
    auto inserted = _dependencyWaiters.emplace(serviceId, EventWaiter{serviceId, eventType});
    INTERNAL_DEBUG("waitForService {} {} 1", serviceId, eventType);
    co_await *inserted.first->second.events.rbegin()->second;
    co_return;
}

bool Ichor::DependencyManager::finishWaitingService(ServiceIdType serviceId, uint64_t eventType, [[maybe_unused]] std::string_view eventName) noexcept {
    bool ret{};
    std::vector<std::unique_ptr<AsyncManualResetEvent>> evts{};

    // caution: setting events and triggering their coroutines can result in the containers used here to be modified, so look the waiter up
    // again after every round. A resumed coroutine can wait for the same event again, which the next round finishes.
    while(true) {
        auto const waiter = _dependencyWaiters.find(serviceId);
        if(waiter == _dependencyWaiters.end()) {
            return ret;
        }

        // Move the matching events out in one pass, keeping the order of the others
        auto &events = waiter->second.events;
        evts.clear();
        auto kept = events.begin();
        for(auto &event : events) {
            if(event.first == eventType) {
                INTERNAL_DEBUG("waitForService set {} {} {}", serviceId, eventName, events.size());
                evts.emplace_back(std::move(event.second));
            } else {
                INTERNAL_DEBUG("waitForService not set {} {} {}", serviceId, event.first, events.size());
                if(&*kept != &event) {
                    *kept = std::move(event);
                }
                ++kept;
            }
        }
        events.erase(kept, events.end());

        if(events.empty()) {
            INTERNAL_DEBUG("waitForService done {} {}", serviceId, eventName);
            _dependencyWaiters.erase(waiter);
            ret = true;
        }

        if(evts.empty()) {
            return ret;
        }
        ret = true;

        for(auto &evt : evts) {
            evt->set();
        }
    }
}

void Ichor::DependencyManager::checkIfCanQuit() noexcept {
    // If a QuitEvent was received, check if this was the last service to stop and quit if so
    if(_quitEventReceived && !_quitDone && _scopedGenerators.empty()) {
        bool allServicesStopped{true};
        for (auto const &svcPair : _services) {
            if(svcPair.second->isInternalManager()) {
                continue;
            }

            if (svcPair.second->getServiceState() != ServiceState::INSTALLED) {
                allServicesStopped = false;
                break;
            }
        }
        if(allServicesStopped) {
            if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                if (!_eventWaiters.empty()) {
                    ICHOR_EMERGENCY_LOG1(_logger, "Bug in Ichor, please submit a bug report.");
                    std::terminate();
                }
                if (!_dependencyWaiters.empty()) {
                    ICHOR_EMERGENCY_LOG1(_logger, "Bug in Ichor, please submit a bug report.");
                    std::terminate();
                }
                if (!_scopedGenerators.empty()) {
                    ICHOR_EMERGENCY_LOG1(_logger, "Bug in Ichor, please submit a bug report.");
                    std::terminate();
                }
            }
            // Only quit once all coroutines and waiters have drained
            if(_eventWaiters.empty() && _dependencyWaiters.empty() && _scopedGenerators.empty()) {
                _eventQueue.quit();
                clearServices();
                _logger = nullptr;
                _quitDone = true;
            }
        }
    }
}

bool Ichor::DependencyManager::hasDependencyWaiter(ServiceIdType serviceId, uint64_t eventType) noexcept {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    auto const it = _dependencyWaiters.find(serviceId);
    if(it != _dependencyWaiters.end()) {
        for(auto const &[evtType, evt] : it->second.events) {
            if(evtType == eventType) {
                return true;
            }
        }
    }
    return false;
}

void Ichor::DependencyManager::handleEventCompletion(Ichor::Event const &evt) {
    auto waitingIt = _eventWaiters.find(evt.id);
    if(waitingIt != end(_eventWaiters)) {
        INTERNAL_DEBUG("handleEventCompletion {}:{} {} events.size {}", evt.id, evt.get_name(), evt.originatingService, waitingIt->second.events.size());

        // Take the waiters out before resuming them: a resumed coroutine can push new async events, which changes _eventWaiters, and a
        // coalesced push of the same type must not join this event, which has already completed.
        auto events = std::move(waitingIt->second.events);
        auto const key = EventWaiterKey{.serviceId = waitingIt->second.waitingSvcId, .eventType = waitingIt->second.eventType};
        _eventWaiters.erase(waitingIt);

        auto const indexIt = _eventWaitersByService.find(key);
        ICHOR_ASSERT(indexIt != _eventWaitersByService.end() && indexIt->second.count != 0, "event {} has waiters but isn't indexed", evt.id);
        if(--indexIt->second.count == 0) {
            _eventWaitersByService.erase(indexIt);
        } else if(indexIt->second.eventId == evt.id) {
            // Rare: the same service pushed more events of this type without coalescing, and this one is done first. Index another one.
            auto const otherIt = std::ranges::find_if(_eventWaiters, [&key](auto const &waiter) {
                return waiter.second.waitingSvcId == key.serviceId && waiter.second.eventType == key.eventType;
            });
            ICHOR_ASSERT(otherIt != _eventWaiters.end(), "event {} of service {} has {} more waiting but none is found", evt.id, key.serviceId, indexIt->second.count);
            indexIt->second.eventId = otherIt->first;
        }

        for(auto &asyncEvt : events) {
            asyncEvt.second->set();
        }
    }
}

std::pair<uint64_t, Ichor::Event*> Ichor::DependencyManager::broadcastEvent(std::unique_ptr<Event> &uniqueEvt) {
    auto const evtType = uniqueEvt->get_type();
    auto const registeredListeners = _eventCallbacks.find(evtType);

    if(registeredListeners == end(_eventCallbacks)) {
        return {0, uniqueEvt.get()};
    }

    // Handlers registered while broadcasting get the next event: they are appended, after these
    auto const listenerCount = registeredListeners->second.size();
    Event *evt = uniqueEvt.get();
    v1::ReferenceCountedPointer<Event> refEvt{};

    for (std::size_t i = 0; i < listenerCount; i++) {
        // Looked up again after every callback, which can register handlers and so move the vector. Handlers aren't removed while broadcasting.
        auto const callbacks = _eventCallbacks.find(evtType);
        ICHOR_ASSERT(callbacks != _eventCallbacks.end() && i < callbacks->second.size(), "a handler of event type {} was removed while broadcasting", evtType);
        EventCallbackInfo const &callbackInfo = *callbacks->second[i];
        auto const service = _services.find(callbackInfo.listeningServiceId);
        if (service == end(_services) ||
            (service->second->getServiceState() != ServiceState::ACTIVE && service->second->getServiceState() != ServiceState::INJECTING)) {
            continue;
        }

        if (callbackInfo.filterServiceId.has_value() && *callbackInfo.filterServiceId != evt->originatingService) {
            continue;
        }

        auto gen = callbackInfo.callback(*evt);
        gen.set_service_id(callbackInfo.listeningServiceId);
        gen.set_priority(service->second->getPriority());

        if (!gen.done()) {
            auto it = gen.begin();

            INTERNAL_DEBUG("state: {} {} {} {} {}", gen.done(), it.get_finished(), it.get_op_state(), it.get_promise_state(), it.get_promise_id());

            if (!it.get_finished()) {
                if constexpr (DO_INTERNAL_DEBUG) {
                    ICHOR_ASSERT_ALWAYS(it.get_has_suspended(), "generator {} is not finished but did not suspend either", it.get_promise_id());
                }
                INTERNAL_DEBUG("contains3 {} {} {}", it.get_promise_id(), _scopedGenerators.contains(it.get_promise_id()), _scopedGenerators.size() + 1);
                
                if(refEvt.has_value()) {
                    addScopedGenerator(it.get_promise_id(), ScopedGenerator{std::make_unique<AsyncGenerator<IchorBehaviour>>(std::move(gen)), refEvt});
                    // _scopedEvents.emplace(it.get_promise_id(), refEvt);
                } else {
                    auto &scoped = addScopedGenerator(it.get_promise_id(), ScopedGenerator{std::make_unique<AsyncGenerator<IchorBehaviour>>(std::move(gen)), std::move(uniqueEvt)});
                    // auto scopedIt = _scopedEvents.emplace(it.get_promise_id(), std::move(uniqueEvt));
                    refEvt = scoped.event;
                    evt = refEvt.get();
                }
                if constexpr (DO_INTERNAL_DEBUG) {
                    // looked up here, the callbacks can change _eventWaiters
                    if (auto const waitingIt = _eventWaiters.find(evt->id); waitingIt != end(_eventWaiters)) {
                        INTERNAL_DEBUG("broadcastEvent {}:{} {} events.size {}", evt->id, evt->get_name(), evt->originatingService, waitingIt->second.events.size());
                    }
                }
            }

//            if(!it.get_finished() && it.get_promise_state() != state::value_not_ready_consumer_active) {
//                _eventQueue.pushPrioritisedEvent<ContinuableEvent>(evt->originatingService, evt->priority, it.get_promise_id());
//            }

            if constexpr (DO_INTERNAL_DEBUG) {
                ICHOR_ASSERT_ALWAYS(!(it.get_finished() && it.get_has_suspended()), "generator {} finished but has suspended", it.get_promise_id());
            }
        }
    }

    return {listenerCount, evt};
}

void Ichor::DependencyManager::runForOrQueueEmpty(std::chrono::milliseconds ms) const noexcept {
    auto now = std::chrono::steady_clock::now();
    auto start = now;
    auto end = now + ms;
    while (now < end && !_eventQueue.shouldQuit()) {
        if(now != start && _started.load(std::memory_order_acquire) && _eventQueue.empty() && _scopedGenerators.empty()) {
            INTERNAL_DEBUG("runForOrQueueEmpty {} {} {} {}", now.time_since_epoch().count(), end.time_since_epoch().count(), _eventQueue.empty(), _scopedGenerators.empty());
            return;
        }
        // value of 1ms may lead to races depending on processor speed
        std::this_thread::sleep_for(5ms);
        now = std::chrono::steady_clock::now();
    }
}

/// Get IService by local ID
/// \param id service id
/// \return optional
[[nodiscard]] tl::optional<Ichor::v1::NeverNull<const Ichor::IService*>> Ichor::DependencyManager::getIService(ServiceIdType id) const noexcept {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    auto const svc = _services.find(id);

    if(svc == _services.end()) {
        return {};
    }

    return svc->second->getIService();
}

tl::optional<Ichor::v1::NeverNull<Ichor::ServiceMeta const*>> Ichor::DependencyManager::getServiceMeta(ServiceIdType id) const noexcept {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    auto const svc = _services.find(id);

    if(svc == _services.end()) {
        return {};
    }

    return v1::NeverNull<ServiceMeta const*>{&svc->second->getMeta()};
}

tl::optional<Ichor::v1::NeverNull<const Ichor::IService*>> Ichor::DependencyManager::getIService(Uuid id) const noexcept {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    auto svc = std::ranges::find_if(_services, [&id](const auto &svcPair) {
        return svcPair.second->getIService()->getServiceGid() == id;
    });

    if(svc == _services.end()) {
        return {};
    }

    return svc->second->getIService();
}

std::vector<Ichor::Dependency> Ichor::DependencyManager::getDependencyRequestsForService(ServiceIdType svcId) const noexcept {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    auto const svc = _services.find(svcId);

    if(svc == _services.end()) {
        return {};
    }

    auto reg = svc->second->getDependencyRegistry();

    if(reg == nullptr) {
        return {};
    }

    std::vector<Dependency> ret;

    for(auto const &r : reg->_registrations) {
        ret.emplace_back(std::get<Dependency>(r.second));
    }

    return ret;
}

Ichor::DependencyManager::DependentServicesView Ichor::DependencyManager::getDependentsForService(ServiceIdType svcId) const noexcept {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    auto const svc = _services.find(svcId);

    if(svc == _services.end()) {
        return Ichor::DependencyManager::DependentServicesView{._dm=this, ._dependees=nullptr};
    }

    return Ichor::DependencyManager::DependentServicesView{._dm=this, ._dependees=&svc->second->getDependees()};
}

std::span<Ichor::Dependency const> Ichor::DependencyManager::getProvidedInterfacesForService(ServiceIdType svcId) const noexcept {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    auto const svc = _services.find(svcId);

    if(svc == _services.end()) {
        return {};
    }

    return svc->second->getInterfaces();
}

Ichor::DependencyManager::TrackersView Ichor::DependencyManager::getTrackersForService(ServiceIdType svcId) const noexcept {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    return TrackersView{._map=&_dependencyRequestTrackers, ._svcId=svcId};
}

std::vector<Ichor::DependencyManager::MissingDependency> Ichor::DependencyManager::getMissingDependencies() const noexcept {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    std::vector<MissingDependency> ret;
    for(auto const &[svcId, svc] : _services) {
        auto const *registry = svc->getDependencyRegistry();
        if(registry == nullptr || svc->getServiceState() != ServiceState::INSTALLED) {
            continue;
        }
        for(auto const &[interfaceHash, registration] : registry->_registrations) {
            auto const &dep = std::get<Dependency>(registration);
            if((dep.flags & DependencyFlags::REQUIRED) != DependencyFlags::REQUIRED || dep.satisfied != 0) {
                continue;
            }
            bool hasFactory{};
            if(auto const trackers = _dependencyRequestTrackers.find(interfaceHash); trackers != _dependencyRequestTrackers.end()) {
                hasFactory = std::ranges::any_of(trackers->second, [](DependencyTrackerInfo const &info) { return info.factory != nullptr; });
            }
            ret.push_back(MissingDependency{.service = svcId, .implementationName = svc->implementationName(), .interfaceName = dep.getInterfaceName(), .hasFactory = hasFactory});
        }
    }
    std::ranges::sort(ret, [](MissingDependency const &a, MissingDependency const &b) { return a.service.value < b.service.value; });
    return ret;
}

std::vector<Ichor::ServiceIdType> Ichor::DependencyManager::getServicesCreatedBy(ServiceIdType svcId) const noexcept {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    std::vector<ServiceIdType> ret;
    for(auto const &[boundId, binding] : _bindings) {
        if(binding.owner == svcId && !binding.removing) {
            ret.push_back(boundId);
        }
    }
    std::ranges::sort(ret, [](ServiceIdType a, ServiceIdType b) { return a.value < b.value; });
    return ret;
}

#ifdef ICHOR_HAVE_STD_STACKTRACE
std::vector<std::tuple<Ichor::Event const &, Ichor::ServiceIdType, std::stacktrace const &>> Ichor::DependencyManager::getServiceIdsWhichHaveActiveCoroutines() const noexcept {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    std::vector<std::tuple<Event const &, ServiceIdType, std::stacktrace const &>> ret;
    ret.reserve(_scopedGenerators.size());

    for(auto const &[promiseId, gen] : _scopedGenerators) {
        // auto evtIt = _scopedEvents.find(promiseId);

        // if(evtIt == _scopedEvents.end()) [[unlikely]] {
        //     ICHOR_EMERGENCY_LOG2(_logger, "Missing scopedEvent for scopedGenerator with promise {}", promiseId);
        //     std::terminate();
        // }

        ret.emplace_back(*(gen.event.get()), gen.generator->get_service_id(), gen.generator->get_stacktrace());
    }

    return ret;
}
#endif

Ichor::DependencyManager::ServicesView Ichor::DependencyManager::getAllServices() const noexcept {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    return ServicesView{&_services};
}

tl::optional<std::string_view> Ichor::DependencyManager::getImplementationNameFor(ServiceIdType serviceId) const noexcept {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    auto const service = _services.find(serviceId);

    if(service == end(_services)) {
        return {};
    }

    return service->second->implementationName();
}

ICHOR_PURE_FUNC_ATTR Ichor::IEventQueue& Ichor::DependencyManager::getEventQueue() const noexcept {
    return _eventQueue;
}

Ichor::Task<tl::expected<void, Ichor::WaitError>> Ichor::DependencyManager::waitForServiceStarted(v1::NeverNull<IService*> svc) {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    if(_quitEventReceived) {
        co_return tl::unexpected(Ichor::WaitError::QUITTING);
    }
    if(svc->getServiceState() == ServiceState::ACTIVE) {
        co_return {};
    }
    co_await waitForService(svc->getServiceId(), StartServiceEvent::TYPE);
    co_return {};
}

Ichor::Task<tl::expected<void, Ichor::WaitError>> Ichor::DependencyManager::waitForServiceStopped(v1::NeverNull<IService*> svc) {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    if(_quitEventReceived) {
        co_return tl::unexpected(Ichor::WaitError::QUITTING);
    }
    if(svc->getServiceState() == ServiceState::ACTIVE) {
        co_return {};
    }
    co_await waitForService(svc->getServiceId(), StopServiceEvent::TYPE);
    co_return {};
}

void Ichor::DependencyManager::setCommunicationChannel(v1::NeverNull<Ichor::CommunicationChannel*> channel) {
    _communicationChannel = channel;
}

void Ichor::DependencyManager::clearCommunicationChannel() {
    _communicationChannel = nullptr;
}

[[nodiscard]] bool Ichor::HasThreadLocalManager() noexcept {
    return Ichor::v1::Detail::_local_dm != nullptr;
}

[[nodiscard]] Ichor::DependencyManager& Ichor::GetThreadLocalManager() noexcept {
    return *Ichor::v1::Detail::_local_dm;
}

// Instantiate the async generator
template class Ichor::AsyncGenerator<void>;
template class Ichor::AsyncGenerator<Ichor::IchorBehaviour>;
template class Ichor::AsyncGenerator<Ichor::StartBehaviour>;
template class Ichor::v1::Detail::AsyncGeneratorPromise<Ichor::StartBehaviour>;
template class Ichor::v1::Detail::AsyncGeneratorPromise<Ichor::IchorBehaviour>;

// ugly hack to catch the place where an exception is thrown
// boost asio/beast are absolutely terrible when it comes to debugging these things
// only works on gcc, probably. See https://stackoverflow.com/a/11674810/1460998
#if ICHOR_USE_UGLY_HACK_EXCEPTION_CATCHING
#include <dlfcn.h>
#include <execinfo.h>
#include <typeinfo>
#include <string>
#include <memory>
#include <cxxabi.h>
#include <cstdlib>

extern "C" void __cxa_throw(void *ex, void *info, void (*dest)(void *)) {
    static void (*const rethrow)(void*,void*,void(*)(void*)) __attribute__ ((noreturn)) = (void (*)(void*,void*,void(*)(void*)))dlsym(RTLD_NEXT, "__cxa_throw");
    rethrow(ex,info,dest);
}
#endif
