#pragma once

#include <ichor/Assert.h>
#include <ichor/PropertyAccess.h>
#include <ichor/Concepts.h>
#include <ichor/coroutines/Task.h>
#include <ichor/dependency_management/DependencyRegister.h>
#include <ichor/dependency_management/IService.h>
#include <tl/expected.h>
#include <atomic>

namespace Ichor {
    template <typename T>
    class AdvancedService;
    class DependencyManager;

    namespace v1::Detail {
        template<class ServiceType, typename... IFaces>
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires DerivedTemplated<ServiceType, AdvancedService> || IsConstructorInjector<ServiceType>
#endif
        class LifecycleManager;

        template<class ServiceType, typename... IFaces>
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires Derived<ServiceType, IService>
#endif
        class DependencyLifecycleManager;

        extern std::atomic<uint64_t> _serviceIdCounter;
    }

    template <typename T>
    class AdvancedService : public IService {
        // Only T, the service deriving from this, constructs it
        friend T;

        template <typename U = T> requires (!RequestsProperties<U> && !RequestsDependencies<U>)
        AdvancedService() noexcept : IService(), _serviceId(ServiceIdType{v1::Detail::_serviceIdCounter.fetch_add(1, std::memory_order_relaxed)}), _serviceDeadline(DEFAULT_DEADLINE), _serviceGid(v1::Detail::generateRandomUuid()), _serviceState(ServiceState::INSTALLED) {

        }

        template <typename U = T> requires (RequestsProperties<U> || RequestsDependencies<U> || HasConfig<U>)
        explicit AdvancedService(Properties&& props) noexcept : IService(), _properties(std::move(props)), _serviceId(ServiceIdType{v1::Detail::_serviceIdCounter.fetch_add(1, std::memory_order_relaxed)}), _serviceDeadline(DEFAULT_DEADLINE), _serviceGid(v1::Detail::generateRandomUuid()), _serviceState(ServiceState::INSTALLED) {

        }

    public:
        // A service is one instance, managed by its lifecycle manager, other services refer to it by its id
        AdvancedService(const AdvancedService&) = delete;
        AdvancedService(AdvancedService&&) = delete;

        ~AdvancedService() noexcept override {
            _serviceState = ServiceState::UNINSTALLED;
        }

        AdvancedService& operator=(const AdvancedService&) = delete;
        AdvancedService& operator=(AdvancedService&&) = delete;

        /// Process-local unique service id
        /// \return id
        [[nodiscard]] ICHOR_PURE_FUNC_ATTR ServiceIdType getServiceId() const noexcept final {
            return _serviceId;
        }

        /// Global unique service id
        /// \return gid
        [[nodiscard]] ICHOR_PURE_FUNC_ATTR Uuid getServiceGid() const noexcept final {
            return _serviceGid;
        }

        /// Name of the user-specified service (e.g. CoutFrameworkLogger)
        /// \return
        [[nodiscard]] ICHOR_PURE_FUNC_ATTR std::string_view getServiceName() const noexcept final {
            return typeName<T>();
        }

        [[nodiscard]] ServiceState getServiceState() const noexcept final {
            return _serviceState;
        }

        [[nodiscard]] RelativeDeadline getServiceDeadline() const noexcept final {
            return _serviceDeadline;
        }

        void setServiceDeadline(RelativeDeadline deadline) noexcept final {
            _serviceDeadline = deadline;
        }

        [[nodiscard]] bool isStarted() const noexcept final {
            return _serviceState == ServiceState::ACTIVE;
        }

        [[nodiscard]] const Properties& getProperties() const noexcept final {
            return _properties;
        }

    protected:
        [[nodiscard]] virtual Task<tl::expected<void, StartError>> start() {
            co_return {};
        }

        [[nodiscard]] virtual Task<void> stop() {
            co_return;
        }

        /// Called once when this service has to stop, before Ichor waits for the services using it and for the coroutines of this service: make
        /// those finish, e.g. by setting the event they wait for. stop() is called after that. Also while start() is suspended, which then has to
        /// finish first as well.
        virtual void onStopRequested() {
        }

        /// Whether this service has to stop, from onStopRequested() until it is started again. For coroutines that wait for more than one thing.
        [[nodiscard]] bool isStopRequested() const noexcept {
            return _stopRequested;
        }

        /// Called on the event loop of this service after DependencyManager::updateProperties() changed properties, in any state: before it
        /// started the new values just are what start() reads. changed has the new values, getProperties() already contains them.
        virtual void onPropertiesChanged([[maybe_unused]] Properties const &changed) {
        }

        /// The settings of this service. Ichor doesn't read them, see ServiceMeta for what it does.
        Properties _properties;
    private:
        void internalUpdateProperties(Properties &&changes) {
            Properties const changed{std::move(changes)};
            for(auto const &[key, value] : changed) {
                _properties.insert_or_assign(key, value);
            }
            onPropertiesChanged(changed);
        }

        ///
        /// \return
        [[nodiscard]] Task<StartBehaviour> internal_start() {
            ICHOR_ASSERT(_serviceState == ServiceState::INSTALLED, "internal_start() service {}:{} is {} instead of INSTALLED", getServiceId(), typeName<T>(), _serviceState);

            INTERNAL_DEBUG("internal_start service {}:{} state {} -> {}", getServiceId(), typeName<T>(), getState(), ServiceState::STARTING);
            _serviceState = ServiceState::STARTING;
            _stopRequested = false;
            tl::expected<void, StartError> outcome = co_await start();

            if(!outcome) {
                INTERNAL_DEBUG("internal_start service {}:{} state {} error starting", getServiceId(), typeName<T>(), getState());
                _serviceState = ServiceState::INSTALLED;
                co_return StartBehaviour::STOPPED;
            }

            INTERNAL_DEBUG("internal_start service {}:{} state {} -> {}", getServiceId(), typeName<T>(), getState(), ServiceState::INJECTING);
            _serviceState = ServiceState::INJECTING;

            co_return {};
        }
        ///
        /// \return true if stopped or already stopped
        [[nodiscard]] Task<StartBehaviour> internal_stop() {
            ICHOR_ASSERT(_serviceState == ServiceState::UNINJECTING, "internal_stop() service {}:{} is {} instead of UNINJECTING", getServiceId(), typeName<T>(), _serviceState);

            INTERNAL_DEBUG("internal_stop service {}:{} state {} -> {}", getServiceId(), typeName<T>(), getState(), ServiceState::STOPPING);
            _serviceState = ServiceState::STOPPING;
            co_await stop();

            INTERNAL_DEBUG("internal_stop service {}:{} state {} -> {}", getServiceId(), typeName<T>(), getState(), ServiceState::INSTALLED);
            _serviceState = ServiceState::INSTALLED;

            co_return {};
        }

        [[nodiscard]] bool internalSetInjected() {
            if(_serviceState != ServiceState::INJECTING) {
                return false;
            }

            INTERNAL_DEBUG("internalSetInjected service {}:{} state {} -> {}", getServiceId(), typeName<T>(), getState(), ServiceState::ACTIVE);
            _serviceState = ServiceState::ACTIVE;
            return true;
        }

        [[nodiscard]] bool internalSetUninjected() {
            // INJECTING: it has to stop before it was injected into others
            if(_serviceState != ServiceState::ACTIVE && _serviceState != ServiceState::INJECTING) {
                return false;
            }

            INTERNAL_DEBUG("internalSetUninjected service {}:{} state {} -> {}", getServiceId(), typeName<T>(), getState(), ServiceState::UNINJECTING);
            _serviceState = ServiceState::UNINJECTING;
            return true;
        }

        void internalRequestStop() {
            _stopRequested = true;
            onStopRequested();
        }

        [[nodiscard]] ServiceState getState() const noexcept {
            return _serviceState;
        }

        void setProperties(Properties&& properties) noexcept(std::is_nothrow_move_assignable_v<Properties>) {
            _properties = std::move(properties);
        }

        [[nodiscard]] T* getImplementation() noexcept {
            return static_cast<T*>(this);
        }

        ServiceIdType const _serviceId;
        RelativeDeadline _serviceDeadline;
        Uuid const _serviceGid;
        ServiceState _serviceState;
        bool _stopRequested{};

        template<class ServiceType, typename... IFaces>
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires DerivedTemplated<ServiceType, AdvancedService> || IsConstructorInjector<ServiceType>
#endif
        friend class v1::Detail::LifecycleManager;

        template<class ServiceType, typename... IFaces>
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires Derived<ServiceType, IService>
#endif
        friend class v1::Detail::DependencyLifecycleManager;

        friend class DependencyManager;
    };
}
