#include <ichor/DependencyManager.h>
#include <algorithm>
#include <iterator>

// Getting services from what they are to what they should be, see Lifecycle.h and docs/10-ServiceLifecycle.md

using Ichor::v1::Detail::DesiredState;
using Ichor::v1::Detail::LifecycleAction;
using Ichor::v1::Detail::LifecycleInputs;
using Ichor::v1::Detail::LifecycleRecord;
using Ichor::v1::Detail::LifecycleTransition;
using Ichor::v1::Detail::ProviderSearch;

namespace {
    // After this many services, other (more urgent) events get their turn
    constexpr uint32_t MAX_SERVICES_PER_RECONCILE_EVENT = 64;

    [[nodiscard]] Ichor::RelativeDeadline reconcileDeadlineOf(Ichor::ILifecycleManager const &svc) noexcept {
        return std::min(svc.getDeadline(), Ichor::INTERNAL_DEPENDENCY_DEADLINE);
    }

    /// Services with a later deadline are stopped later when quitting
    [[nodiscard]] Ichor::RelativeDeadline quitDeadlineOf(Ichor::ILifecycleManager const &svc) noexcept {
        return std::max(svc.getDeadline(), Ichor::INTERNAL_DEPENDENCY_DEADLINE);
    }
}

void Ichor::DependencyManager::markDirty(ILifecycleManager &svc, RelativeDeadline deadline) {
    if(svc._lifecycle.dirtyDeadline == deadline) {
        return;
    }
    svc._lifecycle.dirtyDeadline = deadline;

    auto queue = std::ranges::find_if(_dirtyServices, [deadline](DirtyServices const &dirty) { return dirty.deadline == deadline; });
    if(queue == _dirtyServices.end()) {
        // Emptied ones stay, to reuse their memory: there are only a few different deadlines
        queue = std::ranges::find_if(_dirtyServices, [](DirtyServices const &dirty) { return !dirty.eventQueued; });
        if(queue == _dirtyServices.end()) {
            queue = _dirtyServices.insert(queue, DirtyServices{});
        }
        queue->deadline = deadline;
    }
    queue->ids.push_back(svc.serviceId());
    if(!queue->eventQueued) {
        queue->eventQueued = true;
        _eventQueue.pushEventWithDeadline<ReconcileEvent>(ServiceIdType{0}, deadline);
    }
}

void Ichor::DependencyManager::markDirty(ILifecycleManager &svc) {
    markDirty(svc, reconcileDeadlineOf(svc));
}

void Ichor::DependencyManager::reconcileDirtyServices(RelativeDeadline deadline) {
    // Looked up again for every service: reconciling one can mark others
    auto const findQueue = [this, deadline]() {
        return std::ranges::find_if(_dirtyServices, [deadline](DirtyServices const &dirty) { return dirty.eventQueued && dirty.deadline == deadline; });
    };

    for(uint32_t i = 0; i < MAX_SERVICES_PER_RECONCILE_EVENT; i++) {
        auto const queue = findQueue();
        if(queue == _dirtyServices.end()) {
            return;
        }
        if(queue->next == queue->ids.size()) {
            queue->ids.clear();
            queue->next = 0;
            queue->eventQueued = false;
            return;
        }

        auto const svcIt = _services.find(queue->ids[queue->next]);
        queue->next++;
        if(queue->next == 4096) {
            // In case services keep being marked before it is empty
            queue->ids.erase(queue->ids.begin(), queue->ids.begin() + 4096);
            queue->next = 0;
        }
        if(svcIt == _services.end()) {
            continue;
        }
        auto &svc = *svcIt->second;
        if(svc._lifecycle.dirtyDeadline == deadline) {
            svc._lifecycle.dirtyDeadline = tl::nullopt;
        }
        reconcile(svc, deadline);
    }

    // The rest later, which makes room for events that were pushed since
    _eventQueue.pushEventWithDeadline<ReconcileEvent>(ServiceIdType{0}, deadline);
}

void Ichor::DependencyManager::reconcile(ILifecycleManager &svc, RelativeDeadline deadline) {
    if(svc.isInternalManager()) {
        return;
    }
    auto &lifecycle = svc._lifecycle;

    while(true) {
        auto const state = svc.getServiceState();
        if(_quitEventReceived && state != ServiceState::INSTALLED && deadline >= quitDeadlineOf(svc)) {
            lifecycle.desired = DesiredState::REMOVED;
        }

        releaseLeavingProviders(svc, deadline);
        if(lifecycle.search != ProviderSearch::NONE && state <= ServiceState::ACTIVE && !_quitEventReceived) {
            auto const search = std::exchange(lifecycle.search, ProviderSearch::NONE);
            injectActiveProviders(svc, search == ProviderSearch::MISSING);
        }

        bool const losesRequiredProvider = !lifecycle.leaving.empty() && state != ServiceState::UNINJECTING && state != ServiceState::STOPPING;
        if(!lifecycle.stopRequested && state != ServiceState::INSTALLED && (losesRequiredProvider || lifecycle.desired != DesiredState::RUNNING)) {
            lifecycle.stopRequested = true;
            svc.requestStop();
        }

        auto const *registry = svc.getDependencyRegistry();
        // Also when start() failed: coroutines that the service started before that can still be running
        bool const waitsForCoroutines = state == ServiceState::UNINJECTING || (state == ServiceState::INSTALLED && lifecycle.desired == DesiredState::REMOVED);
        auto const action = nextLifecycleAction(LifecycleInputs{
            .state = state,
            .desired = lifecycle.desired,
            .busy = lifecycle.transition != LifecycleTransition::NONE,
            .satisfied = state != ServiceState::INSTALLED || registry == nullptr || registry->allSatisfied(),
            .losesRequiredProvider = losesRequiredProvider,
            .startFailed = lifecycle.startFailed,
            .inUse = !svc.getDependees().empty() || (waitsForCoroutines && existingCoroutineFor(svc.serviceId())),
            .quitting = _quitEventReceived,
        });
        INTERNAL_DEBUG("reconcile {}:{} deadline {} state {} desired {} busy {} leaving {} dependees {} action {}", svc.serviceId(), svc.implementationName(), deadline.count(), state, static_cast<uint32_t>(lifecycle.desired), lifecycle.transition != LifecycleTransition::NONE, lifecycle.leaving.size(), svc.getDependees().size(), static_cast<uint32_t>(action));

        switch(action) {
            case LifecycleAction::NONE:
                return;
            case LifecycleAction::START:
                if(!startService(svc)) {
                    return;
                }
                break;
            case LifecycleAction::ACTIVATE:
                activateService(svc);
                break;
            case LifecycleAction::UNINJECT:
                uninjectService(svc, deadline);
                break;
            case LifecycleAction::STOP:
                if(!stopService(svc)) {
                    return;
                }
                break;
            case LifecycleAction::REMOVE:
                removeService(svc, deadline);
                // svc doesn't exist anymore
                return;
        }
    }
}

void Ichor::DependencyManager::releaseLeavingProviders(ILifecycleManager &svc, RelativeDeadline deadline) {
    auto &lifecycle = svc._lifecycle;
    auto const state = svc.getServiceState();
    // stop() may still use them
    if(lifecycle.leaving.empty() || state == ServiceState::STOPPING) {
        return;
    }

    auto const leaving = std::exchange(lifecycle.leaving, {});
    for(auto const providerId : leaving) {
        auto const providerIt = _services.find(providerId);
        ICHOR_ASSERT(providerIt != _services.end(), "provider {} was removed while {}:{} uses it", providerId, svc.serviceId(), svc.implementationName());
        auto &provider = *providerIt->second;

        if(state != ServiceState::INSTALLED && svc.needsProvider(provider)) {
            lifecycle.leaving.push_back(providerId);
            continue;
        }

        svc.releaseProvider(&provider);
        // There may be another one, which was ignored while it had this one
        if(lifecycle.search == ProviderSearch::NONE) {
            lifecycle.search = ProviderSearch::MISSING;
        }
        if(provider.getDependees().empty()) {
            markDirty(provider, deadline);
        }
    }
}

void Ichor::DependencyManager::injectActiveProviders(ILifecycleManager &svc, bool onlyMissing) {
    for(auto *entry : activeProvidersFor(svc, onlyMissing)) {
        injectProvider(*entry->second, svc);
    }
}

bool Ichor::DependencyManager::injectProvider(ILifecycleManager &provider, ILifecycleManager &svc) {
    auto const *filter = provider.getMeta().filter();
    if(filter != nullptr && !filter->compareTo(svc)) {
        INTERNAL_DEBUG("injectProvider {}:{} rejected by the filter '{}' of {}:{}", svc.serviceId(), svc.implementationName(), filter->getDescription(), provider.serviceId(), provider.implementationName());
        return false;
    }

    if(!svc.takeProvider(&provider)) {
        return false;
    }
    svc._lifecycle.startFailed = false;
    return true;
}

bool Ichor::DependencyManager::startService(ILifecycleManager &svc) {
    svc._lifecycle.stopRequested = false;
    _servicesNotInstalled++;

    auto gen = svc.start();
    gen.set_service_id(svc.serviceId());
    gen.set_deadline(Deadline::fromNow(reconcileDeadlineOf(svc)));
    auto it = gen.begin();

    if(!it.get_finished()) {
        if constexpr (DO_INTERNAL_DEBUG || DO_INTERNAL_COROUTINE_DEBUG) {
            ICHOR_ASSERT_ALWAYS(it.get_has_suspended(), "generator {} is not finished but did not suspend either", it.get_promise_id());
        }
        svc._lifecycle.transition = LifecycleTransition::STARTING;
        // Its ContinuableStartEvent calls finishTransition()
        addScopedGenerator(it.get_promise_id(), ScopedGenerator{std::make_unique<AsyncGenerator<StartBehaviour>>(std::move(gen)), v1::make_reference_counted<StartServiceEvent>(_eventQueue.getNextEventId(), svc.serviceId(), Deadline::fromNow(reconcileDeadlineOf(svc)), svc.serviceId())});
        return false;
    }

    finishStartingService(svc);
    return true;
}

void Ichor::DependencyManager::finishStartingService(ILifecycleManager &svc) {
    if(svc.getServiceState() == ServiceState::INJECTING) {
        return;
    }

    ICHOR_ASSERT(svc.getServiceState() == ServiceState::INSTALLED, "service {}:{} is {} after its start() finished", svc.serviceId(), svc.implementationName(), svc.getServiceState());
    INTERNAL_DEBUG("start() of {}:{} failed", svc.serviceId(), svc.implementationName());
    svc._lifecycle.startFailed = true;
    countStopped(svc);
    finishStateWaiters(svc.serviceId(), true, WaitError::START_FAILED);
}

void Ichor::DependencyManager::activateService(ILifecycleManager &svc) {
    bool const injected = svc.setInjected();
    ICHOR_ASSERT(injected, "couldn't activate {}:{}, it is {}", svc.serviceId(), svc.implementationName(), svc.getServiceState());

    if(!svc.getInterfaces().empty()) {
        for(auto *entry : possibleDependentsOf(svc)) {
            auto &dependent = *entry->second;
            if(&dependent == &svc) {
                continue;
            }
            if(dependent.getServiceState() > ServiceState::ACTIVE) {
                // It can still be using a previous one. It looks for providers once it has stopped.
                dependent._lifecycle.search = ProviderSearch::ALL;
                continue;
            }
            if(injectProvider(svc, dependent) && dependent.getServiceState() == ServiceState::INSTALLED) {
                markDirty(dependent);
            }
        }
    }

    finishStateWaiters(svc.serviceId(), true, {});
}

void Ichor::DependencyManager::uninjectService(ILifecycleManager &svc, RelativeDeadline deadline) {
    // It also goes this way when it has to stop right after starting
    bool const uninjected = svc.setUninjected();
    ICHOR_ASSERT(uninjected, "couldn't uninject {}:{}, it is {}", svc.serviceId(), svc.implementationName(), svc.getServiceState());
    if(!svc._lifecycle.stopRequested) {
        svc._lifecycle.stopRequested = true;
        svc.requestStop();
    }

    for(auto const dependeeId : svc.getDependees()) {
        auto const dependeeIt = _services.find(dependeeId);
        if(dependeeIt == _services.end()) {
            ICHOR_ASSERT(false, "service {} uses {}:{} but doesn't exist", dependeeId, svc.serviceId(), svc.implementationName());
            continue;
        }
        dependeeIt->second->_lifecycle.leaving.push_back(svc.serviceId());
        // With the deadline of what stops svc, so that everything stopped at once is stopping before one of them can be replaced by another
        markDirty(*dependeeIt->second, deadline);
    }
}

bool Ichor::DependencyManager::stopService(ILifecycleManager &svc) {
    if(_logger != nullptr && svc.serviceId() == _logger->getFrameworkServiceId()) {
        _logger = nullptr;
    }

    auto gen = svc.stop();
    gen.set_service_id(svc.serviceId());
    gen.set_deadline(Deadline::fromNow(reconcileDeadlineOf(svc)));
    auto it = gen.begin();

    if(!it.get_finished()) {
        if constexpr (DO_INTERNAL_DEBUG || DO_INTERNAL_COROUTINE_DEBUG) {
            ICHOR_ASSERT_ALWAYS(it.get_has_suspended(), "generator {} is not finished but did not suspend either", it.get_promise_id());
        }
        svc._lifecycle.transition = LifecycleTransition::STOPPING;
        addScopedGenerator(it.get_promise_id(), ScopedGenerator{std::make_unique<AsyncGenerator<StartBehaviour>>(std::move(gen)), v1::make_reference_counted<StopServiceEvent>(_eventQueue.getNextEventId(), svc.serviceId(), Deadline::fromNow(reconcileDeadlineOf(svc)), svc.serviceId())});
        return false;
    }

    finishStoppingService(svc);
    return true;
}

void Ichor::DependencyManager::finishStoppingService(ILifecycleManager &svc) {
    ICHOR_ASSERT_ALWAYS(svc.getServiceState() == ServiceState::INSTALLED, "service {}:{} is {} instead of INSTALLED after its stop() finished", svc.serviceId(), svc.implementationName(), svc.getServiceState());
    ICHOR_ASSERT(svc.getDependees().empty(), "service {}:{} is stopped but still used by {}", svc.serviceId(), svc.implementationName(), fmt::join(svc.getDependees(), ", "));

    countStopped(svc);
    clearServiceRegistrations(svc.serviceId());
    finishStateWaiters(svc.serviceId(), false, {});
}

void Ichor::DependencyManager::finishTransition(ServiceIdType svcId) {
    auto const svcIt = _services.find(svcId);
    ICHOR_ASSERT(svcIt != _services.end(), "service {} was removed while it was starting or stopping", svcId);
    auto &svc = *svcIt->second;

    auto const transition = std::exchange(svc._lifecycle.transition, LifecycleTransition::NONE);
    ICHOR_ASSERT(transition != LifecycleTransition::NONE, "service {}:{} wasn't starting or stopping", svcId, svc.implementationName());
    if(transition == LifecycleTransition::STARTING) {
        finishStartingService(svc);
    } else {
        finishStoppingService(svc);
    }
    reconcile(svc, reconcileDeadlineOf(svc));
}

void Ichor::DependencyManager::removeService(ILifecycleManager &svc, RelativeDeadline deadline) {
    auto const svcId = svc.serviceId();
    finishStateWaiters(svcId, true, WaitError::SERVICE_REMOVED);
    forgetDependenciesOfRemovedService(svc, deadline);
    removeInternalService(svcId);
}

void Ichor::DependencyManager::forgetDependenciesOfRemovedService(ILifecycleManager &svc, RelativeDeadline deadline) {
    auto &dependencies = svc.getDependencies();
    for(auto const providerId : dependencies) {
        auto const providerIt = _services.find(providerId);

        if(providerIt == _services.end()) {
            continue;
        }

        auto &provider = *providerIt->second;
        provider.getDependees().erase(svc.serviceId());
        if(provider.getServiceState() == ServiceState::UNINJECTING && provider.getDependees().empty()) {
            markDirty(provider, deadline);
        }
    }
    dependencies.clear();
}

void Ichor::DependencyManager::quitServices() {
    if(_quitEventReceived) {
        return;
    }
    _quitEventReceived = true;
    _lastQuitProgress = std::chrono::steady_clock::now();

    for(auto const &[key, svc] : _services) {
        // INSTALLED in a transition: its start() or stop() is done, but that still has to be handled
        if(svc->isInternalManager() || (svc->getServiceState() == ServiceState::INSTALLED && svc->_lifecycle.transition == LifecycleTransition::NONE)) {
            continue;
        }
        auto &group = _quitGroups[quitDeadlineOf(*svc)];
        group.ids.push_back(svc->serviceId());
        group.notStopped++;
    }
    quitNextServices(false);

    // Nothing that others wait for has to happen anymore
    std::vector<ServiceIdType> waitedFor{};
    waitedFor.reserve(_stateWaiters.size());
    for(auto const &[svcId, waiters] : _stateWaiters) {
        waitedFor.push_back(svcId);
    }
    for(auto const svcId : waitedFor) {
        finishStateWaiters(svcId, true, WaitError::QUITTING);
        finishStateWaiters(svcId, false, WaitError::QUITTING);
    }
}

void Ichor::DependencyManager::quitNextServices(bool stalled) {
    // Only the order of the deadlines matters here. Leaving it to the queue isn't enough: a stop() can take longer than the time in between them.
    auto next = _quitGroups.begin();
    while(next != _quitGroups.end() && (next->second.notStopped == 0 || (stalled && next->second.asked))) {
        next = next->second.notStopped == 0 ? _quitGroups.erase(next) : std::next(next);
    }
    if(next == _quitGroups.end() || next->second.asked) {
        return;
    }

    auto &[deadline, group] = *next;
    group.asked = true;
    for(auto const svcId : group.ids) {
        if(auto const svcIt = _services.find(svcId); svcIt != _services.end()) {
            markDirty(*svcIt->second, deadline);
        }
    }
}

void Ichor::DependencyManager::continueStalledQuit() {
    auto const now = std::chrono::steady_clock::now();
    if(now - _lastQuitProgress < QUIT_STALL_TIMEOUT) {
        return;
    }
    _lastQuitProgress = now;
    if(std::ranges::all_of(_quitGroups, [](auto const &group) { return group.second.asked; })) {
        return;
    }

    for(auto const &[deadline, group] : _quitGroups) {
        for(auto const svcId : group.ids) {
            auto const svcIt = _services.find(svcId);
            if(group.asked && svcIt != _services.end() && svcIt->second->getServiceState() != ServiceState::INSTALLED) {
                ICHOR_LOG_WARN(_logger, "service {}:{} is still {} while quitting, asking services with a later deadline to stop as well", svcId, svcIt->second->implementationName(), svcIt->second->getServiceState());
            }
        }
    }
    quitNextServices(true);
}

void Ichor::DependencyManager::countStopped(ILifecycleManager const &svc) {
    _servicesNotInstalled--;
    if(!_quitEventReceived) {
        return;
    }
    // Services are never started anymore, so this was one of them
    auto const group = _quitGroups.find(quitDeadlineOf(svc));
    ICHOR_ASSERT(group != _quitGroups.end() && group->second.notStopped > 0, "service {}:{} stopped while quitting but wasn't running", svc.serviceId(), svc.implementationName());
    group->second.notStopped--;
    _lastQuitProgress = std::chrono::steady_clock::now();
    quitNextServices(false);
}

void Ichor::DependencyManager::finishStateWaiters(ServiceIdType svcId, bool started, tl::optional<WaitError> error) {
    if(_stateWaiters.empty()) {
        return;
    }
    auto const waitersIt = _stateWaiters.find(svcId);
    if(waitersIt == _stateWaiters.end()) {
        return;
    }

    // Taken out first: a resumed coroutine can wait again
    auto const matching = std::ranges::stable_partition(waitersIt->second, [started](StateWaiter const *waiter) { return waiter->forStart != started; });
    std::vector<StateWaiter*> const finished(matching.begin(), matching.end());
    waitersIt->second.erase(matching.begin(), matching.end());
    if(waitersIt->second.empty()) {
        _stateWaiters.erase(waitersIt);
    }

    for(auto *waiter : finished) {
        waiter->error = error;
        // Resumes the coroutine that owns waiter
        waiter->evt.set();
    }
}

Ichor::Task<tl::expected<void, Ichor::WaitError>> Ichor::DependencyManager::waitForState(ServiceIdType svcId, bool started) {
    if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
        if (this != Ichor::v1::Detail::_local_dm) [[unlikely]] {
            ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
            std::terminate();
        }
    }

    if(_quitEventReceived) {
        co_return tl::unexpected(WaitError::QUITTING);
    }
    auto const svcIt = _services.find(svcId);
    if(svcIt == _services.end() ? !started : svcIt->second->getServiceState() == (started ? ServiceState::ACTIVE : ServiceState::INSTALLED)) {
        co_return {};
    }
    // When waiting for a service to start that isn't there: its InsertServiceEvent may still have to be handled

    StateWaiter waiter{.forStart = started};
    _stateWaiters[svcId].push_back(&waiter);
    co_await waiter.evt;

    if(waiter.error) {
        co_return tl::unexpected(*waiter.error);
    }
    co_return {};
}

Ichor::Task<tl::expected<void, Ichor::WaitError>> Ichor::DependencyManager::waitForServiceStarted(v1::NeverNull<IService*> svc) {
    return waitForState(svc->getServiceId(), true);
}

Ichor::Task<tl::expected<void, Ichor::WaitError>> Ichor::DependencyManager::waitForServiceStopped(v1::NeverNull<IService*> svc) {
    return waitForState(svc->getServiceId(), false);
}

Ichor::Task<tl::expected<void, Ichor::WaitError>> Ichor::DependencyManager::waitForServiceStarted(ServiceIdType svcId) {
    return waitForState(svcId, true);
}

Ichor::Task<tl::expected<void, Ichor::WaitError>> Ichor::DependencyManager::waitForServiceStopped(ServiceIdType svcId) {
    return waitForState(svcId, false);
}
