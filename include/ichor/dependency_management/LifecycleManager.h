#pragma once

#include <ichor/Assert.h>
#include <ichor/coroutines/AsyncGenerator.h>
#include <ichor/CoreTypes.h>
#include <ichor/Concepts.h>
#include <ichor/dependency_management/ILifecycleManager.h>
#include <ichor/dependency_management/AdvancedService.h>
#include <ichor/dependency_management/ConstructorInjectionService.h>
#include <ichor/stl/StaticVector.h>

namespace Ichor::v1::Detail {
    extern thread_local unordered_set<ServiceIdType, ServiceIdHash> emptyDependencies;

    /// This lifecycle manager is created when the underlying service requests 0 dependencies
    /// It contains optimizations for dealing with dependencies.
    /// \tparam ServiceType
    /// \tparam IFaces
    template<class ServiceType, typename... IFaces>
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
    requires DerivedTemplated<ServiceType, AdvancedService> || IsConstructorInjector<ServiceType>
#endif
    class LifecycleManager final : public ILifecycleManager {
    public:
        template <typename U = ServiceType> requires RequestsProperties<U>
        explicit LifecycleManager(Properties&& properties) : _interfaces(), _service(std::forward<Properties>(properties)) {
            (_interfaces.emplace_back(typeNameHash<IFaces>(), typeName<IFaces>(), DependencyFlags::NONE, false),...);
        }

        /// extra: further constructor arguments of the service, its Config if it has one
        template <typename First, typename... Extra>
        explicit LifecycleManager(Properties&& properties, First&& first, Extra&&... extra) : _interfaces(), _service(std::forward<Properties>(properties), std::forward<First>(first), std::forward<Extra>(extra)...) {
            (_interfaces.emplace_back(typeNameHash<IFaces>(), typeName<IFaces>(), DependencyFlags::NONE, false),...);
        }

        template <typename U = ServiceType> requires (!RequestsProperties<U>)
        explicit LifecycleManager(Properties&& properties) : _interfaces(), _service() {
            (_interfaces.emplace_back(typeNameHash<IFaces>(), typeName<IFaces>(), DependencyFlags::NONE, false),...);
            _service.setProperties(std::forward<Properties>(properties));
        }

        ~LifecycleManager() final = default;

        template<typename... Interfaces, typename... Extra>
        [[nodiscard]]
        static std::unique_ptr<LifecycleManager<ServiceType, Interfaces...>> create(Properties&& properties, InterfacesList_t<Interfaces...>, Extra&&... extra) {
            return std::make_unique<LifecycleManager<ServiceType, Interfaces...>>(std::forward<Properties>(properties), std::forward<Extra>(extra)...);
        }

        std::vector<Dependency*> interestedInDependencyGoingOffline(ILifecycleManager *dependentService) noexcept final {
            return {};
        }

        StartBehaviour dependencyOnline(v1::NeverNull<ILifecycleManager*> dependentService) final {
            return StartBehaviour::DONE;
        }

        AsyncGenerator<StartBehaviour> dependencyOffline(v1::NeverNull<ILifecycleManager*> dependentService, std::vector<Dependency*> const &deps) final {
            ICHOR_ASSERT_ALWAYS(false, "{}::{}() should never be called", "LifecycleManager", __func__);
        }

        void finishDependencyOffline(v1::NeverNull<ILifecycleManager*> dependentService, std::vector<Dependency*> const &deps) final {
            ICHOR_ASSERT_ALWAYS(false, "{}::{}() should never be called", "LifecycleManager", __func__);
        }

        [[nodiscard]]
        unordered_set<ServiceIdType, ServiceIdHash> &getDependencies() noexcept final {
            return emptyDependencies;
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
            co_return co_await _service.internal_start(nullptr);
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

        [[nodiscard]] ServiceType& getService() noexcept {
            return _service;
        }

        [[nodiscard]] uint64_t getPriority() const noexcept final {
            return _service.getServicePriority();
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
            return nullptr;
        }

        [[nodiscard]] bool isInternalManager() const noexcept final {
            return false;
        }

        /// Someone is interested in us, inject ourself into them
        /// \param keyOfInterfaceToInject
        /// \param serviceIdOfOther
        /// \param fn
        void insertSelfInto(uint64_t keyOfInterfaceToInject, ServiceIdType serviceIdOfOther, std::function<void(v1::NeverNull<void*>, IService&)> &fn) final {
            if constexpr (sizeof...(IFaces) > 0) {
                insertSelfInto2<sizeof...(IFaces), IFaces...>(keyOfInterfaceToInject, fn);
                _serviceIdsOfDependees.insert(serviceIdOfOther);
            }
        }

        /// See insertSelfInto
        /// \param keyOfInterfaceToInject
        /// \param serviceIdOfOther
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

        /// The underlying service got stopped and someone else is asking us to remove ourselves from them.
        /// \param keyOfInterfaceToInject
        /// \param serviceIdOfOther
        /// \param fn
        void removeSelfInto(uint64_t keyOfInterfaceToInject, ServiceIdType serviceIdOfOther, std::function<void(v1::NeverNull<void*>, IService&)> &fn) final {
            INTERNAL_DEBUG("removeSelfInto2() svc {} removing svc {}", serviceId(), serviceIdOfOther);
            if constexpr (sizeof...(IFaces) > 0) {
                insertSelfInto2<sizeof...(IFaces), IFaces...>(keyOfInterfaceToInject, fn);
                // This is erased by the dependency manager
                _serviceIdsOfDependees.erase(serviceIdOfOther);
            }
        }

    private:
        v1::StaticVector<Dependency, sizeof...(IFaces)> _interfaces;
        ServiceType _service;
        unordered_set<ServiceIdType, ServiceIdHash> _serviceIdsOfDependees; // services that depend on this service
    };
}
