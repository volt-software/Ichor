#pragma once

#include <ichor/services/network/IConnectionService.h>
#include <ichor/services/network/IClientFactory.h>
#include <ichor/services/logging/Logger.h>
#include <ichor/DependencyManager.h>
#include <ichor/ScopedServiceProxy.h>

namespace Ichor::v1 {
    template <typename NetworkType, typename NetworkInterfaceType = IConnectionService>
    class ClientFactory final : public IClientFactory<NetworkInterfaceType>, public AdvancedService<ClientFactory<NetworkType, NetworkInterfaceType>> {
    public:
        ClientFactory(DependencyRegister &reg, Properties properties) : AdvancedService<ClientFactory<NetworkType, NetworkInterfaceType>>(std::move(properties)) {
            reg.registerDependency<ILogger>(this, DependencyFlags::REQUIRED, AdvancedService<ClientFactory<NetworkType, NetworkInterfaceType>>::getProperties());
        }
        ~ClientFactory() final = default;

        ConnectionIdType createNewConnection(NeverNull<IService*> requestingSvc, Properties properties) final {
            pruneRemovedConnections();

            // A Filter would make the connection match other services than requestingSvc
            properties.erase("Filter");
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

            GetThreadLocalEventQueue().template pushEvent<StopServiceEvent>(AdvancedService<ClientFactory<NetworkType, NetworkInterfaceType>>::getServiceId(), connection->second.service, true, StopReason::AUTOMATIC);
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
            // A Filter would make the connection match other services than the requester
            newProps.erase("Filter");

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
        DependencyTrackerRegistration _factoryRegistration{};
    };
}
