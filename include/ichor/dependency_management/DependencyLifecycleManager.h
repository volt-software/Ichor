#pragma once

#include <ichor/Assert.h>
#include <fmt/ranges.h>
#include <ichor/coroutines/AsyncGenerator.h>
#include <ichor/dependency_management/ILifecycleManager.h>
#include <ichor/event_queues/IEventQueue.h>
#include <ichor/stl/StaticVector.h>

namespace Ichor::v1::Detail {
    template<class ServiceType, typename... IFaces>
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
    requires Derived<ServiceType, IService>
#endif
    class DependencyLifecycleManager final : public ILifecycleManager {
    public:
        /// extra: further constructor arguments of the service, its Config if it has one
        template <typename... Extra>
        explicit DependencyLifecycleManager(Properties&& properties, Extra&&... extra) : _interfaces(), _registry(), _service(_registry, std::move(properties), std::forward<Extra>(extra)...) {
            (_interfaces.emplace_back(typeNameHash<IFaces>(), typeName<IFaces>(), DependencyFlags::NONE, false),...);
        }

        ~DependencyLifecycleManager() final = default;

        template<typename... Interfaces, typename... Extra>
        [[nodiscard]]
        static std::unique_ptr<DependencyLifecycleManager<ServiceType, Interfaces...>> create(Properties&& properties, InterfacesList_t<Interfaces...>, Extra&&... extra) {
            return std::make_unique<DependencyLifecycleManager<ServiceType, Interfaces...>>(std::move(properties), std::forward<Extra>(extra)...);
        }

        std::vector<Dependency*> interestedInDependencyGoingOffline(ILifecycleManager *dependentService) noexcept final {
            std::vector<Dependency*> ret;

            if(!_serviceIdsOfInjectedDependencies.contains(dependentService->serviceId())) {
                INTERNAL_DEBUG("interestedInDependencyGoingOffline() svc {}:{} already injected/removed\n", serviceId(), implementationName());
                return ret;
            }

            if(_serviceIdsOfInjectedDependenciesButGoingAway.contains(dependentService->serviceId())) {
                INTERNAL_DEBUG("interestedInDependencyGoingOffline() svc {}:{} already uninjecting\n", serviceId(), implementationName());
                return ret;
            }

            // With Selects, which registration a provider filled depends on its labels: remembered by dependencyOnline()
            if(_registry.hasSelects()) {
                if(_filledRegistrations == nullptr) {
                    return ret;
                }
                if(auto const filled = _filledRegistrations->find(dependentService->serviceId()); filled != _filledRegistrations->end()) {
                    ret = filled->second;
                }
                return ret;
            }

            for(auto const &interface : dependentService->getInterfaces()) {
                auto dep = _registry.find(interface, true);
                INTERNAL_DEBUG("interestedInDependencyGoingOffline() svc {}:{} interface {} {} dependent {}:{}", serviceId(), implementationName(), interface.getInterfaceName(), getServiceState(), dependentService->serviceId(), dependentService->implementationName());

                if(dep == _registry.end()) {
                    INTERNAL_DEBUG("interestedInDependencyGoingOffline() not found");
                    continue;
                }

                ret.push_back(&std::get<Dependency>(dep->second));
            }

            return ret;
        }

        StartBehaviour dependencyOnline(v1::NeverNull<ILifecycleManager*> dependentService) final {
            INTERNAL_DEBUG("dependencyOnline() svc {}:{} {} dependent {}:{}", serviceId(), implementationName(), getServiceState(), dependentService->serviceId(), dependentService->implementationName());

            if(_serviceIdsOfInjectedDependencies.contains(dependentService->serviceId())) {
                INTERNAL_DEBUG("dependencyOnline() svc {}:{} already injected\n", serviceId(), implementationName());
                return StartBehaviour::DONE;
            }

            if constexpr (DO_INTERNAL_DEBUG) {
                for (auto id: _serviceIdsOfInjectedDependencies) {
                    INTERNAL_DEBUG("dependency: {}", id);
                }
                for (auto id: _serviceIdsOfDependees) {
                    INTERNAL_DEBUG("dependee: {}", id);
                }
            }

            auto interested = DependencyChange::NOT_FOUND;

            bool const hasSelects = _registry.hasSelects();
            for(auto const &interface : dependentService->getInterfaces()) {
                auto depIt = hasSelects ? _registry.findFor(interface.interfaceNameHash, dependentService->serviceId(), dependentService->getMeta().labels()) : _registry.find(interface, false);

                if(depIt == _registry.end()) {
                    continue;
                }

                auto &dep = std::get<Dependency>(depIt->second);
                // Its previous provider may not have been removed yet, and removing that after injecting this one could undo the injection.
                // The DependencyManager offers the active providers again once it is removed (replaceLostProviders()).
                if((dep.flags & DependencyFlags::ALLOW_MULTIPLE) != DependencyFlags::ALLOW_MULTIPLE && !_serviceIdsOfInjectedDependenciesButGoingAway.empty()) {
                    INTERNAL_DEBUG("dependencyOnline() svc {}:{} other dependencies are still going away", serviceId(), implementationName());
                    continue;
                }
                if(hasSelects) {
                    if(_filledRegistrations == nullptr) {
                        _filledRegistrations = std::make_unique<unordered_map<ServiceIdType, std::vector<Dependency*>, ServiceIdHash>>();
                    }
                    (*_filledRegistrations)[dependentService->serviceId()].push_back(&dep);
                }

                INTERNAL_DEBUG("dependencyOnline() dep {} {} {}", dep.getInterfaceName(), dep.satisfied, dep.flags);
                if(dep.satisfied == 0) {
                    interested = DependencyChange::FOUND;
                }

                _serviceIdsOfInjectedDependencies.insert(dependentService->serviceId());
                injectIntoSelfDoubleDispatch(dep.interfaceNameHash, dependentService);
                dep.satisfied++;
            }

            if(interested == DependencyChange::FOUND && getServiceState() <= ServiceState::INSTALLED && _registry.allSatisfied()) {
                return StartBehaviour::STARTED;
            }

            return StartBehaviour::DONE;
        }

        /// @brief Removes a dependency registered with this lifecycle manager. Requires the dependencies returned from interestedInDependencyGoingOffline. It is forbidden to call this function if the dependency is hasn't first gone through dependencyOnline.
        ///        The following situations can occur:
        ///        - The dependency going away is an optional dependency and does not require stopping this service and returns DONE.
        ///        - The dependency going away is a required dependency, but there are multiple inserted and is not the last one (precondition dep->satisfied > 1) so it does not require stopping this service and returns DONE.
        ///        - The dependency going away is a required dependency and is the only one of its type, so stopping this service is required. In that case, there are several sub options:
        ///            - This service is in the INSTALLED state and does not requiring stopping this service and returns DONE.
        ///            - This service is in the STARTING or INJECTING state, so we need to wait until the DependencyOnlineEvent is finished, after which this service should be in the ACTIVE state and continue with the next sub option:
        ///            - This service is in the ACTIVE state and has not yet pushed a DependencyOfflineEvent: push a DependencyOfflineEvent and wait for that to finish and continue with the first UNINJECTING sub option
        ///            - This service is in the ACTIVE state and a previous required dependency has already pushed a DependencyOfflineEvent and that one is waiting for it to finish, then this call also needs to wait for the DependencyOfflineEvent and continue with the first UNINJECTION sub option
        ///            - This service is in the UNINJECTING state (precondition all previous dependencyOffline from the two ACTIVE states described above are done waiting on the DependencyOfflineEvent) and doesn't wait for any event but simply returns STOP_ME     
        /// @param dependentService The service going away, which is a dependency of this service
        /// @param depInterfaces returned from interestedInDependencyGoingOffline
        /// @return 
        AsyncGenerator<StartBehaviour> dependencyOffline(v1::NeverNull<ILifecycleManager*> dependentService, std::vector<Dependency*> const &depInterfaces) final {
            INTERNAL_DEBUG("dependencyOffline() svc {}:{} {} dependent {}:{}", serviceId(), implementationName(), getServiceState(), dependentService->serviceId(), dependentService->implementationName());

            if constexpr(DO_INTERNAL_DEBUG) {
                ICHOR_ASSERT_ALWAYS(!depInterfaces.empty(), "dependencyOffline() svc {}:{} for dependency {}:{} without interfaces", serviceId(), implementationName(), dependentService->serviceId(), dependentService->implementationName());
                ICHOR_ASSERT_ALWAYS(_serviceIdsOfInjectedDependencies.contains(dependentService->serviceId()), "dependencyOffline() svc {}:{} for dependency {}:{} that isn't injected", serviceId(), implementationName(), dependentService->serviceId(), dependentService->implementationName());
                ICHOR_ASSERT_ALWAYS(!_serviceIdsOfInjectedDependenciesButGoingAway.contains(dependentService->serviceId()), "dependencyOffline() svc {}:{} for dependency {}:{} that is already uninjecting", serviceId(), implementationName(), dependentService->serviceId(), dependentService->implementationName());
                ICHOR_ASSERT_ALWAYS(getServiceState() != ServiceState::UNINSTALLED, "dependencyOffline() svc {}:{} for dependency {}:{} while UNINSTALLED", serviceId(), implementationName(), dependentService->serviceId(), dependentService->implementationName());
            }

            auto interested = DependencyChange::NOT_FOUND;
            StartBehaviour ret = StartBehaviour::DONE;

            if constexpr (DO_INTERNAL_DEBUG) {
                for (auto id: _serviceIdsOfInjectedDependencies) {
                    INTERNAL_DEBUG("dependency: {}", id);
                }
                for (auto id: _serviceIdsOfDependees) {
                    INTERNAL_DEBUG("dependee: {}", id);
                }
            }

            _serviceIdsOfInjectedDependenciesButGoingAway.insert(dependentService->serviceId());

            // The service's stop() is still running (it suspended) and can still use the dependency. STOP_ME makes the DependencyManager finish
            // the dependency going offline once that stop is done.
            if(getServiceState() == ServiceState::STOPPING) {
                INTERNAL_DEBUG("dependencyOffline() svc {}:{} STOPPING, removing the dependency after the stop", serviceId(), implementationName());
                for(auto *dep : depInterfaces) {
                    dep->satisfied--;

                    ICHOR_ASSERT(dep->satisfied != std::numeric_limits<decltype(dep->satisfied)>::max(), "svc {}:{} dependency {} went offline more often than it came online", serviceId(), implementationName(), dep->getInterfaceName());
                }
                co_return StartBehaviour::STOP_ME;
            }

            for(auto *dep : depInterfaces) {
                // dependency should not be marked as unsatisfied if there is at least one other of the same type present
                dep->satisfied--;

                ICHOR_ASSERT(dep->satisfied != std::numeric_limits<decltype(dep->satisfied)>::max(), "svc {}:{} dependency {} went offline more often than it came online", serviceId(), implementationName(), dep->getInterfaceName());

                bool const requiredDepWentAway = (dep->flags & DependencyFlags::REQUIRED) == DependencyFlags::REQUIRED && dep->satisfied == 0;

                if(requiredDepWentAway && (getServiceState() == ServiceState::STARTING || getServiceState() == ServiceState::INJECTING)) {
                    INTERNAL_DEBUG("{}:{}:{} dependencyOffline waitForService {} {} {} {}", serviceId(), _service.getServiceName(), getServiceState(), interested, dep->satisfied, dep->flags, getDependees().size());
                    co_await waitForService(serviceId(), DependencyOnlineEvent::TYPE);


                    ICHOR_ASSERT_ALWAYS(getServiceState() == ServiceState::ACTIVE, "dependencyOffline() svc {}:{} is {} instead of ACTIVE after waiting for it to start", serviceId(), implementationName(), getServiceState());
                }

                if(requiredDepWentAway && interested != DependencyChange::FOUND_AND_STOP_ME && (getServiceState() == ServiceState::ACTIVE || getServiceState() == ServiceState::UNINJECTING)) {
                    INTERNAL_DEBUG("{}:{}:{} dependencyOffline stopping {}", serviceId(), _service.getServiceName(), getServiceState(), interested);

                    if(getServiceState() == ServiceState::ACTIVE) {
                        if(!hasDependencyWaiter(serviceId(), DependencyOfflineEvent::TYPE)) {
                            GetThreadLocalEventQueue().template pushPrioritisedEvent<DependencyOfflineEvent>(serviceId(), INTERNAL_DEPENDENCY_EVENT_PRIORITY - 1, false);
                        }
                        co_await waitForService(serviceId(), DependencyOfflineEvent::TYPE);
                        INTERNAL_DEBUG("{}:{}:{} dependencyOffline stopping {} pushPrioritisedEventAsync done", serviceId(), _service.getServiceName(), getServiceState(), interested);

                        ICHOR_ASSERT(_serviceIdsOfDependees.empty(), "dependencyOffline() svc {}:{} still has dependees {} after stopping", serviceId(), implementationName(), fmt::join(_serviceIdsOfDependees, ", "));
                    } else {
                        if(hasDependencyWaiter(serviceId(), DependencyOfflineEvent::TYPE)) {
                            co_await waitForService(serviceId(), DependencyOfflineEvent::TYPE);
                        }
                    }

                    if(getServiceState() == ServiceState::UNINJECTING) {
                        interested = DependencyChange::FOUND_AND_STOP_ME;

                        ret = StartBehaviour::STOP_ME;
                        INTERNAL_DEBUG("{}:{}:{} dependencyOffline stopped {}", serviceId(), _service.getServiceName(), getServiceState(), interested);
                    } else {
                        interested = DependencyChange::FOUND;
                    }
                } else if(interested != DependencyChange::FOUND_AND_STOP_ME) {
                    interested = DependencyChange::FOUND;
                }
            }

            co_return ret;
        }


        void finishDependencyOffline(v1::NeverNull<ILifecycleManager*> dependentService, std::vector<Dependency*> const &depInterfaces) final {
            INTERNAL_DEBUG("finishDependencyOffline() svc {}:{} {} dependent {}:{}", serviceId(), implementationName(), getServiceState(), dependentService->serviceId(), dependentService->implementationName());

            if constexpr(DO_INTERNAL_DEBUG) {
                ICHOR_ASSERT_ALWAYS(_serviceIdsOfInjectedDependenciesButGoingAway.contains(dependentService->serviceId()), "finishDependencyOffline() svc {}:{} for dependency {}:{} that isn't going away", serviceId(), implementationName(), dependentService->serviceId(), dependentService->implementationName());
                //
                // if(getServiceState() < ServiceState::INJECTING) [[unlikely]] {
                //     INTERNAL_DEBUG("{}:{}:{} finishDependencyOffline tried to finish dependency offline but the service itself is already (un)installed. If this is a ConstructorInjectionService, it will have no implementation in this case.", serviceId(), _service.getServiceName(), getServiceState());
                //     std::terminate();
                // }
                //
                // if(dependentService->getServiceState() < ServiceState::INJECTING) [[unlikely]] {
                //     INTERNAL_DEBUG("{}:{}:{} finishDependencyOffline tried to finish dependency offline but the dependentService {}:{}:{} is already (un)installed. If this is a ConstructorInjectionService, it will have no implementation in this case.", serviceId(), _service.getServiceName(), getServiceState(), dependentService->serviceId(), dependentService->implementationName(), dependentService->getServiceState());
                //     std::terminate();
                // }
            }

            for(auto *dep : depInterfaces) {
                INTERNAL_DEBUG("{}:{}:{} finishDependencyOffline {} {}", serviceId(), _service.getServiceName(), getServiceState(), dep->satisfied, dep->flags);
                removeSelfIntoDoubleDispatch(dep->interfaceNameHash, dependentService);
            }

            _serviceIdsOfInjectedDependenciesButGoingAway.erase(dependentService->serviceId());
            _serviceIdsOfInjectedDependencies.erase(dependentService->serviceId());
            if(_filledRegistrations != nullptr) {
                _filledRegistrations->erase(dependentService->serviceId());
            }
        }

        /// We found a dependency that we're interested in, tell that dependency to inject itself into us
        /// We take this roundabout way because we have no way of casting the servicetype embedded in the lifecycle manager to the correct type
        /// \param keyOfInterfaceToInject
        /// \param dependentService
        void injectIntoSelfDoubleDispatch(uint64_t keyOfInterfaceToInject, v1::NeverNull<ILifecycleManager*> dependentService) {
            INTERNAL_DEBUG("injectIntoSelfDoubleDispatch() svc {} adding dependency {}", serviceId(), dependentService->serviceId());
            auto dep = _registry._registrations.find(keyOfInterfaceToInject);

            ICHOR_ASSERT(dep != end(_registry._registrations), "svc {}:{} has no registration for the interface {} of dependency {}", serviceId(), implementationName(), keyOfInterfaceToInject, dependentService->serviceId());

            dependentService->insertSelfInto(keyOfInterfaceToInject, serviceId(), std::get<1>(dep->second));
        }

        /// Someone is interested in us, inject ourself into them
        /// \param keyOfInterfaceToInject
        /// \param serviceIdOfOther
        /// \param fn
        void insertSelfInto(uint64_t keyOfInterfaceToInject, ServiceIdType serviceIdOfOther, std::function<void(v1::NeverNull<void*>, IService&)> &fn) final {
            INTERNAL_DEBUG("insertSelfInto() svc {} telling svc {} to add us", serviceId(), serviceIdOfOther);
            if constexpr (sizeof...(IFaces) > 0) {
                insertSelfInto2<sizeof...(IFaces), IFaces...>(keyOfInterfaceToInject, fn);
                _serviceIdsOfDependees.insert(serviceIdOfOther);
            }
        }

        /// Someone is interested in us, inject ourself into them. Recursive templated function
        /// \tparam i
        /// \tparam Iface1
        /// \tparam otherIfaces
        /// \param keyOfInterfaceToInject
        /// \param fn
        template <int i, typename Iface1, typename... otherIfaces>
        void insertSelfInto2(uint64_t keyOfInterfaceToInject, std::function<void(v1::NeverNull<void*>, IService&)> &fn) {
            if(typeNameHash<Iface1>() == keyOfInterfaceToInject) {
                fn(static_cast<Iface1*>(_service.getImplementation()), static_cast<IService&>(_service));
            } else {
                if constexpr(i > 1) {
                    insertSelfInto2<sizeof...(otherIfaces), otherIfaces...>(keyOfInterfaceToInject, fn);
                }
            }
        }

        void removeSelfIntoDoubleDispatch(uint64_t keyOfInterfaceToInject, v1::NeverNull<ILifecycleManager*> dependentService) {
            INTERNAL_DEBUG("removeSelfIntoDoubleDispatch() svc {} removing dependency {}", serviceId(), dependentService->serviceId());
            auto dep = _registry._registrations.find(keyOfInterfaceToInject);

            ICHOR_ASSERT(dep != end(_registry._registrations), "svc {}:{} has no registration for the interface {} of dependency {}", serviceId(), implementationName(), keyOfInterfaceToInject, dependentService->serviceId());

            dependentService->removeSelfInto(keyOfInterfaceToInject, serviceId(), std::get<2>(dep->second));
        }

        /// The underlying service got stopped and someone else is asking us to remove ourselves from them.
        /// \param keyOfInterfaceToInject
        /// \param serviceIdOfOther
        /// \param fn
        void removeSelfInto(uint64_t keyOfInterfaceToInject, ServiceIdType serviceIdOfOther, std::function<void(v1::NeverNull<void*>, IService&)> &fn) final {
            INTERNAL_DEBUG("removeSelfInto() svc {} telling svc {} to remove us", serviceId(), serviceIdOfOther);
            if constexpr (sizeof...(IFaces) > 0) {
                insertSelfInto2<sizeof...(IFaces), IFaces...>(keyOfInterfaceToInject, fn);
                // This is erased by the dependency manager
                _serviceIdsOfDependees.erase(serviceIdOfOther);
            }
        }

        [[nodiscard]]
        unordered_set<ServiceIdType, ServiceIdHash> &getDependencies() noexcept final {
            return _serviceIdsOfInjectedDependencies;
        }

        [[nodiscard]]
        unordered_set<ServiceIdType, ServiceIdHash> &getDependees() noexcept final {
            return _serviceIdsOfDependees;
        }

        [[nodiscard]]
        AsyncGenerator<StartBehaviour> startAfterDependencyOnline() final {
            auto startBehaviour = co_await _service.internal_start(nullptr);

            if(startBehaviour == StartBehaviour::DONE) {
                co_return StartBehaviour::STARTED;
            }

            co_return startBehaviour;
        }

        [[nodiscard]]
        AsyncGenerator<StartBehaviour> start() final {
            co_return co_await _service.internal_start(&_registry);
        }

        [[nodiscard]]
        AsyncGenerator<StartBehaviour> stop() final {
            co_return co_await _service.internal_stop();
        }

        [[nodiscard]]
        bool setInjected() final {
            return _service.internalSetInjected();
        }

        [[nodiscard]]
        bool setUninjected() final {
            return _service.internalSetUninjected();
        }

        [[nodiscard]] ICHOR_PURE_FUNC_ATTR std::string_view implementationName() const noexcept final {
            return _service.getServiceName();
        }

        [[nodiscard]] ICHOR_PURE_FUNC_ATTR uint64_t type() const noexcept final {
            return typeNameHash<ServiceType>();
        }

        [[nodiscard]] ICHOR_PURE_FUNC_ATTR ServiceIdType serviceId() const noexcept final {
            return _service.getServiceId();
        }

        [[nodiscard]] uint64_t getPriority() const noexcept final {
            return _service.getServicePriority();
        }

        [[nodiscard]] ServiceType& getService() noexcept {
            return _service;
        }

        [[nodiscard]] ServiceState getServiceState() const noexcept final {
            return _service.getState();
        }

        [[nodiscard]] v1::NeverNull<IService*> getIService() noexcept final {
            return static_cast<IService *>(&_service);
        }

        [[nodiscard]] v1::NeverNull<IService const*> getIService() const noexcept final {
            return static_cast<IService const *>(&_service);
        }

        [[nodiscard]] std::span<Dependency const> getInterfaces() const noexcept final {
            return std::span<Dependency const>{_interfaces.begin(), _interfaces.size()};
        }

        [[nodiscard]] Properties const & getProperties() const noexcept final {
            return _service._properties;
        }

        bool updateProperties(Properties &&changes) final {
            _service.internalUpdateProperties(std::move(changes));
            return true;
        }

        bool updateConfig(Ichor::v1::any &&config) final {
            return updateServiceConfig(_service, std::move(config));
        }

        [[nodiscard]] DependencyRegister const * getDependencyRegistry() const noexcept final {
            return &_registry;
        }

        [[nodiscard]] bool isInternalManager() const noexcept final {
            return false;
        }

    private:
        v1::StaticVector<Dependency, sizeof...(IFaces)> _interfaces;
        DependencyRegister _registry;
        ServiceType _service;
        unordered_set<ServiceIdType, ServiceIdHash> _serviceIdsOfInjectedDependencies; // Services that this service depends on.
        unordered_set<ServiceIdType, ServiceIdHash> _serviceIdsOfInjectedDependenciesButGoingAway; // Services that this service depends on.
        unordered_set<ServiceIdType, ServiceIdHash> _serviceIdsOfDependees; // services that depend on this service
        std::unique_ptr<unordered_map<ServiceIdType, std::vector<Dependency*>, ServiceIdHash>> _filledRegistrations; // only with Selects: the registrations each injected service filled. Allocated when the first one is injected.
    };
}
