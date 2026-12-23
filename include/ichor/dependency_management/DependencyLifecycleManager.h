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
        explicit DependencyLifecycleManager(Properties&& properties, Extra&&... extra) : _interfaces(), _registry(), _service(construct(_registry, properties, std::forward<Extra>(extra)...)) {
            (_interfaces.emplace_back(typeNameHash<IFaces>(), typeName<IFaces>(), DependencyFlags::NONE, false),...);
            if constexpr (DeclaresDependencies<ServiceType>) {
                _registry.registerDeclaredDependencies(&_service);
                // construct() didn't give it the properties
                if constexpr (!takesProperties<Extra...>) {
                    _service.setProperties(std::move(properties));
                }
            }
        }

        ~DependencyLifecycleManager() final = default;

        template<typename... Interfaces, typename... Extra>
        [[nodiscard]]
        static std::unique_ptr<DependencyLifecycleManager<ServiceType, Interfaces...>> create(Properties&& properties, InterfacesList_t<Interfaces...>, Extra&&... extra) {
            return std::make_unique<DependencyLifecycleManager<ServiceType, Interfaces...>>(std::move(properties), std::forward<Extra>(extra)...);
        }

        bool takeProvider(v1::NeverNull<ILifecycleManager*> provider) final {
            INTERNAL_DEBUG("takeProvider() svc {}:{} {} provider {}:{}", serviceId(), implementationName(), getServiceState(), provider->serviceId(), provider->implementationName());

            if(_serviceIdsOfInjectedDependencies.contains(provider->serviceId())) {
                INTERNAL_DEBUG("takeProvider() svc {}:{} already injected", serviceId(), implementationName());
                return false;
            }

            bool filledMissing{};
            bool const hasSelects = _registry.hasSelects();
            auto const interfaces = provider->getInterfaces();
            for(auto const &interface : interfaces) {
                auto depIt = hasSelects ? _registry.findFor(interface.interfaceNameHash, provider->serviceId(), provider->getMeta().labels()) : _registry.find(interface, false);

                if(depIt == _registry.end()) {
                    continue;
                }

                auto &dep = std::get<Dependency>(depIt->second);
                // Which registrations it filled can't be told from its interfaces if it has more than one (another provider may have filled
                // some of them), or with Selects
                if(hasSelects || interfaces.size() > 1) {
                    if(_filledRegistrations == nullptr) {
                        _filledRegistrations = std::make_unique<unordered_map<ServiceIdType, std::vector<Dependency*>, ServiceIdHash>>();
                    }
                    (*_filledRegistrations)[provider->serviceId()].push_back(&dep);
                }

                INTERNAL_DEBUG("takeProvider() dep {} {} {}", dep.getInterfaceName(), dep.satisfied, dep.flags);
                filledMissing = filledMissing || dep.satisfied == 0;

                _serviceIdsOfInjectedDependencies.insert(provider->serviceId());
                injectIntoSelfDoubleDispatch(dep.interfaceNameHash, provider);
                dep.satisfied++;
            }

            return filledMissing;
        }

        [[nodiscard]] bool needsProvider(ILifecycleManager &provider) noexcept final {
            bool needs{};
            forEachFilledRegistration(provider, [&needs](Dependency &dep) {
                needs = needs || (dep.satisfied == 1 && (dep.flags & DependencyFlags::REQUIRED) == DependencyFlags::REQUIRED);
            });
            return needs;
        }

        void releaseProvider(v1::NeverNull<ILifecycleManager*> provider) final {
            INTERNAL_DEBUG("releaseProvider() svc {}:{} {} provider {}:{}", serviceId(), implementationName(), getServiceState(), provider->serviceId(), provider->implementationName());
            ICHOR_ASSERT(_serviceIdsOfInjectedDependencies.contains(provider->serviceId()), "svc {}:{} releases provider {}:{}, which isn't injected", serviceId(), implementationName(), provider->serviceId(), provider->implementationName());

            forEachFilledRegistration(*provider, [this, provider](Dependency &dep) {
                ICHOR_ASSERT(dep.satisfied != 0, "svc {}:{} dependency {} lost more providers than it got", serviceId(), implementationName(), dep.getInterfaceName());
                dep.satisfied--;
                removeSelfIntoDoubleDispatch(dep.interfaceNameHash, provider);
            });

            _serviceIdsOfInjectedDependencies.erase(provider->serviceId());
            if(_filledRegistrations != nullptr) {
                _filledRegistrations->erase(provider->serviceId());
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
        void insertSelfInto(uint64_t keyOfInterfaceToInject, ServiceIdType serviceIdOfOther, InjectFunction const &fn) final {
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
        void insertSelfInto2(uint64_t keyOfInterfaceToInject, InjectFunction const &fn) {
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
        void removeSelfInto(uint64_t keyOfInterfaceToInject, ServiceIdType serviceIdOfOther, InjectFunction const &fn) final {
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
        AsyncGenerator<StartBehaviour> start() final {
            co_return co_await _service.internal_start();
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

        void requestStop() final {
            _service.internalRequestStop();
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

        [[nodiscard]] RelativeDeadline getDeadline() const noexcept final {
            return _service.getServiceDeadline();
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
        /// A service that declares its Dependencies doesn't need to take a DependencyRegister, nor properties. Moves from properties if it does.
        template <typename... Extra>
        [[nodiscard]] static ServiceType construct(DependencyRegister &registry, Properties &properties, Extra&&... extra) {
            if constexpr (RequestsDependenciesWith<ServiceType, Extra...>) {
                return ServiceType(registry, std::move(properties), std::forward<Extra>(extra)...);
            } else {
                static_assert(DeclaresDependencies<ServiceType>, "the service has to take a DependencyRegister or declare its Dependencies");
                if constexpr (takesProperties<Extra...>) {
                    return ServiceType(std::move(properties), std::forward<Extra>(extra)...);
                } else {
                    static_assert(sizeof...(Extra) == 0, "a service with a Config has to take it in its constructor, after the Properties");
                    return ServiceType();
                }
            }
        }

        template <typename... Extra>
        static constexpr bool takesProperties = RequestsDependenciesWith<ServiceType, Extra...> || requires(Properties &&props, Extra&&... extra) {
            ServiceType(std::move(props), std::forward<Extra>(extra)...);
        };

        /// Calls fn(Dependency &) for the registrations takeProvider() injected provider into
        template <typename Fn>
        void forEachFilledRegistration(ILifecycleManager &provider, Fn &&fn) {
            if(_filledRegistrations != nullptr) {
                if(auto const filled = _filledRegistrations->find(provider.serviceId()); filled != _filledRegistrations->end()) {
                    for(auto *dep : filled->second) {
                        fn(*dep);
                    }
                    return;
                }
            }
            // It has one interface
            for(auto const &interface : provider.getInterfaces()) {
                if(auto const dep = _registry.find(interface, true); dep != _registry.end()) {
                    fn(std::get<Dependency>(dep->second));
                }
            }
        }

        v1::StaticVector<Dependency, sizeof...(IFaces)> _interfaces;
        DependencyRegister _registry;
        ServiceType _service;
        unordered_set<ServiceIdType, ServiceIdHash> _serviceIdsOfInjectedDependencies; // Services that this service depends on.
        unordered_set<ServiceIdType, ServiceIdHash> _serviceIdsOfDependees; // services that depend on this service
        std::unique_ptr<unordered_map<ServiceIdType, std::vector<Dependency*>, ServiceIdHash>> _filledRegistrations; // key = provider, see takeProvider(). Allocated when needed.
    };
}
