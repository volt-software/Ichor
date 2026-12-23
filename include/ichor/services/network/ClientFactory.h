#pragma once

#include <ichor/services/network/IConnectionService.h>
#include <ichor/services/network/IClientFactory.h>
#include <ichor/services/logging/Logger.h>
#include <ichor/DependencyManager.h>
#include <ichor/ScopedServiceProxy.h>
#include <ichor/dependency_management/Dependencies.h>
#include <ichor/events/InternalEvents.h>
#include <ichor/services/timer/ITimerFactory.h>
#include <algorithm>
#include <chrono>

namespace Ichor::v1 {
    /// Creates a connection for every service with a dependency on NetworkInterfaceType, using the Address and Port in the properties of that
    /// dependency, and those of connect().
    ///
    /// If the connection of a required dependency is lost or can't be made, the service gets a new one after a while: 100 ms at first, doubled
    /// every time up to 30 s, and 100 ms again once a connection lasted 30 s. Needs an ITimerFactory (e.g. from a TimerFactoryFactory) for that.
    template <typename NetworkType, typename NetworkInterfaceType = IConnectionService>
    class ClientFactory final : public IClientFactory<NetworkInterfaceType>, public AdvancedService<ClientFactory<NetworkType, NetworkInterfaceType>> {
    public:
        using RegisteredDependencies = Ichor::Dependencies<Required<ILogger>, Optional<ITimerFactory>, Many<NetworkInterfaceType>>;
        using Creates = Ichor::Creates<NetworkInterfaceType>;

        ClientFactory(DependencyRegister &reg, Properties properties) : AdvancedService<ClientFactory<NetworkType, NetworkInterfaceType>>(std::move(properties)) {
            reg.registerDependency<ILogger>(this, DependencyFlags::REQUIRED, AdvancedService<ClientFactory<NetworkType, NetworkInterfaceType>>::getProperties());
            // Not required: only to reconnect, and not every NetworkType needs one
            reg.registerDependency<ITimerFactory>(this, DependencyFlags::NONE);
            // Not required: to be told when those of connect() are there and when they go away
            reg.registerDependency<NetworkInterfaceType>(this, DependencyFlags::ALLOW_MULTIPLE);
        }
        ~ClientFactory() final = default;

        Task<tl::expected<ConnectionRef<NetworkInterfaceType>, ConnectError>> connect(NeverNull<IService*> requestingSvc, Properties properties) final {
            std::erase_if(_owned, [](auto const &owned) { return owned.second.expired(); });

            // Offered to this factory only, see addDependencyInstance()
            auto const service = GetThreadLocalManager().template createServiceManagerFor<NetworkType, NetworkInterfaceType>(AdvancedService<ClientFactory<NetworkType, NetworkInterfaceType>>::getServiceId(), std::move(properties), requestingSvc->getServicePriority())->getServiceId();
            ICHOR_LOG_TRACE(_logger, "Connecting {} for {}", service, requestingSvc->getServiceId());
            auto state = std::make_shared<Detail::ConnectionState<NetworkInterfaceType>>();
            state->service = service;
            state->requester = requestingSvc->getServiceId();
            _owned.emplace(service, state);

            auto const started = co_await GetThreadLocalManager().waitForServiceStarted(service);
            // This factory may not exist anymore from here on

            if(!started) {
                switch(started.error()) {
                    case WaitError::START_FAILED:
                        GetThreadLocalEventQueue().template pushEvent<StopServiceEvent>(state->requester, service, true);
                        co_return tl::unexpected(ConnectError::FAILED);
                    case WaitError::SERVICE_REMOVED:
                        co_return tl::unexpected(ConnectError::CLOSED);
                    case WaitError::QUITTING:
                        break;
                }
                co_return tl::unexpected(ConnectError::QUITTING);
            }
            co_return ConnectionRef<NetworkInterfaceType>{std::move(state)};
        }

        void closeConnections(NeverNull<IService*> requestingSvc) final {
            for(auto const &[service, weakState] : _owned) {
                if(auto const state = weakState.lock(); state != nullptr && state->requester == requestingSvc->getServiceId()) {
                    GetThreadLocalEventQueue().template pushEvent<StopServiceEvent>(state->requester, service, true);
                }
            }
        }

    private:
        Task<tl::expected<void, Ichor::StartError>> start() final {
            _factoryRegistration = GetThreadLocalManager().template registerFactory<NetworkInterfaceType>(this, this);

            co_return {};
        }

        Task<void> stop() final {
            _factoryRegistration.reset();
            _reconnects.clear();

            co_return;
        }

        /// A connection for a service requesting NetworkInterfaceType with an Address and Port in the properties of its request
        tl::optional<ServiceIdType> createFor(v1::AlwaysNull<NetworkInterfaceType*>, FactoryRequest const &req) {
            if(!req.properties) {
                ICHOR_LOG_TRACE(_logger, "Missing properties when creating new connection {}", req.requester);
                return {};
            }

            if(!req.properties.value()->contains("Address")) {
                ICHOR_LOG_TRACE(_logger, "Missing address when creating new connection {}", req.requester);
                return {};
            }

            if(!req.properties.value()->contains("Port")) {
                ICHOR_LOG_TRACE(_logger, "Missing port when creating new connection {}", req.requester);
                return {};
            }

            if(auto const reconnect = _reconnects.find(req.requester); reconnect != _reconnects.end()) {
                if(reconnect->second.waiting) {
                    ICHOR_LOG_TRACE(_logger, "Not reconnecting for {} yet", req.requester);
                    return {};
                }
                reconnect->second.lastAttempt = std::chrono::steady_clock::now();
            }

            ICHOR_LOG_TRACE(_logger, "{} creating {} for {}", typeName<ClientFactory<NetworkType, NetworkInterfaceType>>(), typeName<NetworkInterfaceType>(), req.requester);
            auto newProps = *req.properties.value();

            return GetThreadLocalManager().template createServiceManager<NetworkType, NetworkInterfaceType>(std::move(newProps), req.priority)->getServiceId();
        }

        /// The connection of a service that still requests it closed or couldn't be made
        void createdServiceLost(v1::AlwaysNull<NetworkInterfaceType*>, FactoryRequest const &req) {
            std::erase_if(_reconnects, [](auto const &reconnect) { return !GetThreadLocalManager().getImplementationNameFor(reconnect.first).has_value(); });

            if((req.dependency.flags & DependencyFlags::REQUIRED) != DependencyFlags::REQUIRED) {
                return;
            }

            auto const [it, first] = _reconnects.try_emplace(req.requester);
            auto &reconnect = it->second;
            if(first || std::chrono::steady_clock::now() - reconnect.lastAttempt >= MAX_RECONNECT_DELAY) {
                reconnect.delay = MIN_RECONNECT_DELAY;
            } else {
                reconnect.delay = std::min(2 * reconnect.delay, MAX_RECONNECT_DELAY);
            }
            reconnect.waiting = true;

            if(_timerFactory == nullptr) {
                ICHOR_LOG_WARN(_logger, "No connection for {}, reconnecting needs an ITimerFactory", req.requester);
                return;
            }
            ICHOR_LOG_WARN(_logger, "No connection for {}, reconnecting in {} ms", req.requester, reconnect.delay.count());
            startReconnectTimer(req.requester, reconnect);
        }

        struct Reconnect final {
            std::chrono::milliseconds delay{};
            std::chrono::steady_clock::time_point lastAttempt{};
            bool waiting{};
            tl::optional<TimerRef> timer{};
        };

        void startReconnectTimer(ServiceIdType requester, Reconnect &reconnect) {
            reconnect.timer = _timerFactory->createTimer();
            reconnect.timer->setFireOnce(true);
            reconnect.timer->setChronoInterval(reconnect.delay);
            reconnect.timer->setCallback([this, requester]() {
                auto const it = _reconnects.find(requester);
                if(it == _reconnects.end() || !it->second.waiting) {
                    return;
                }
                it->second.waiting = false;
                // Ichor calls createFor() again
                GetThreadLocalEventQueue().template pushPrioritisedEvent<AddTrackerEvent>(AdvancedService<ClientFactory<NetworkType, NetworkInterfaceType>>::getServiceId(), INTERNAL_INSERT_SERVICE_EVENT_PRIORITY, typeNameHash<NetworkInterfaceType>());
            });
            reconnect.timer->startTimer();
        }

        void addDependencyInstance(Ichor::ScopedServiceProxy<ITimerFactory*> timerFactory, IService &) {
            _timerFactory = std::move(timerFactory);
            for(auto &[requester, reconnect] : _reconnects) {
                if(reconnect.waiting) {
                    startReconnectTimer(requester, reconnect);
                }
            }
        }
        void removeDependencyInstance(Ichor::ScopedServiceProxy<ITimerFactory*>, IService &) {
            for(auto &[requester, reconnect] : _reconnects) {
                reconnect.timer.reset();
            }
            _timerFactory = nullptr;
        }

        void addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService &) {
            _logger = std::move(logger);

        }
        void removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*>, IService &) {
            _logger.reset();
        }

        void addDependencyInstance(Ichor::ScopedServiceProxy<NetworkInterfaceType*> connection, IService &service) {
            // Others are connections that are offered to every service
            if(auto const owned = _owned.find(service.getServiceId()); owned != _owned.end()) {
                if(auto const state = owned->second.lock(); state != nullptr) {
                    state->connection = std::move(connection);
                }
            }
        }
        void removeDependencyInstance(Ichor::ScopedServiceProxy<NetworkInterfaceType*>, IService &service) {
            auto const owned = _owned.find(service.getServiceId());
            if(owned == _owned.end()) {
                return;
            }
            if(auto const state = owned->second.lock(); state != nullptr) {
                state->connection = nullptr;
            }
            _owned.erase(owned);
            // If it was lost instead of closed: it would otherwise wait for a new connection
            GetThreadLocalEventQueue().template pushEvent<StopServiceEvent>(AdvancedService<ClientFactory<NetworkType, NetworkInterfaceType>>::getServiceId(), service.getServiceId(), true);
        }

        friend DependencyRegister;
        friend DependencyManager;

        static constexpr std::chrono::milliseconds MIN_RECONNECT_DELAY{100};
        static constexpr std::chrono::milliseconds MAX_RECONNECT_DELAY{30'000};

        Ichor::ScopedServiceProxy<ILogger*> _logger {};
        Ichor::ScopedServiceProxy<ITimerFactory*> _timerFactory {};
        unordered_map<ServiceIdType, Reconnect, ServiceIdHash> _reconnects{}; // key = a service that lost its connection at some point
        unordered_map<ServiceIdType, std::weak_ptr<Detail::ConnectionState<NetworkInterfaceType>>, ServiceIdHash> _owned{}; // those of connect()
        DependencyTrackerRegistration _factoryRegistration{};
    };
}
