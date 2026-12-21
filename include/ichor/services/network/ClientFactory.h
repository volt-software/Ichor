#pragma once

#include <ichor/services/network/IConnectionService.h>
#include <ichor/services/network/IClientFactory.h>
#include <ichor/services/logging/Logger.h>
#include <ichor/DependencyManager.h>
#include <ichor/ScopedServiceProxy.h>
#include <ichor/dependency_management/Dependencies.h>

namespace Ichor::v1 {
    template <typename NetworkType, typename NetworkInterfaceType = IConnectionService>
    class ClientFactory final : public IClientFactory<NetworkInterfaceType>, public AdvancedService<ClientFactory<NetworkType, NetworkInterfaceType>> {
    public:
        using RegisteredDependencies = Ichor::Dependencies<Required<ILogger>, Many<NetworkInterfaceType>>;
        using Creates = Ichor::Creates<NetworkInterfaceType>;

        ClientFactory(DependencyRegister &reg, Properties properties) : AdvancedService<ClientFactory<NetworkType, NetworkInterfaceType>>(std::move(properties)) {
            reg.registerDependency<ILogger>(this, DependencyFlags::REQUIRED, AdvancedService<ClientFactory<NetworkType, NetworkInterfaceType>>::getProperties());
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

        ConnectionIdType createNewConnection(NeverNull<IService*> requestingSvc, Properties properties) final {
            pruneRemovedConnections();

            ConnectionIdType count = ++_connectionCounter;

            ICHOR_LOG_TRACE(_logger, "Creating new connection {}", count.value);

            // Ichor removes it together with requestingSvc
            auto connection = GetThreadLocalManager().template createServiceManagerFor<NetworkType, NetworkInterfaceType>(requestingSvc->getServiceId(), std::move(properties), requestingSvc->getServicePriority());
            _connections.emplace(count, Connection{.requester = requestingSvc->getServiceId(), .service = connection->getServiceId()});
            return count;
        }

        void removeConnection(NeverNull<IService*> requestingSvc, ConnectionIdType connectionId) final {
            ICHOR_LOG_TRACE(_logger, "Removing connection {}", connectionId.value);
            auto const connection = _connections.find(connectionId);

            if(connection == end(_connections) || connection->second.requester != requestingSvc->getServiceId()) {
                ICHOR_LOG_TRACE(_logger, "Connection {} not found", connectionId.value);
                return;
            }

            GetThreadLocalEventQueue().template pushEvent<StopServiceEvent>(AdvancedService<ClientFactory<NetworkType, NetworkInterfaceType>>::getServiceId(), connection->second.service, true);
            _connections.erase(connection);
        }

    private:
        Task<tl::expected<void, Ichor::StartError>> start() final {
            _factoryRegistration = GetThreadLocalManager().template registerFactory<NetworkInterfaceType>(this, this);

            co_return {};
        }

        Task<void> stop() final {
            _factoryRegistration.reset();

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

            ICHOR_LOG_TRACE(_logger, "{} creating {} for {}", typeName<ClientFactory<NetworkType, NetworkInterfaceType>>(), typeName<NetworkInterfaceType>(), req.requester);
            auto newProps = *req.properties.value();

            return GetThreadLocalManager().template createServiceManager<NetworkType, NetworkInterfaceType>(std::move(newProps), req.priority)->getServiceId();
        }

        /// Ichor removes the connections of createNewConnection() together with their requester, forget those every now and then
        void pruneRemovedConnections() {
            if(_connections.size() < _pruneAt) {
                return;
            }
            std::erase_if(_connections, [](auto const &connection) {
                return !GetThreadLocalManager().getImplementationNameFor(connection.second.service).has_value();
            });
            _pruneAt = std::max<std::size_t>(16, 2 * _connections.size());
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

        struct Connection final {
            ServiceIdType requester;
            ServiceIdType service;
        };

        Ichor::ScopedServiceProxy<ILogger*> _logger {};
        ConnectionIdType _connectionCounter{};
        unordered_map<ConnectionIdType, Connection, ConnectionIdHash> _connections{}; // those of createNewConnection()
        std::size_t _pruneAt{16};
        unordered_map<ServiceIdType, std::weak_ptr<Detail::ConnectionState<NetworkInterfaceType>>, ServiceIdHash> _owned{}; // those of connect()
        DependencyTrackerRegistration _factoryRegistration{};
    };
}
