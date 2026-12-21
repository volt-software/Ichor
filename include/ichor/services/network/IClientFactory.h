#pragma once

#include <ichor/Assert.h>
#include <ichor/ScopedServiceProxy.h>
#include <ichor/coroutines/Task.h>
#include <ichor/event_queues/IEventQueue.h>
#include <ichor/events/InternalEvents.h>
#include <ichor/stl/NeverAlwaysNull.h>
#include <ichor/dependency_management/IService.h>
#include <ichor/stl/StrongTypedef.h>
#include <tl/expected.h>
#include <memory>
#include <utility>

namespace Ichor::v1 {
    struct ConnectionIdType : StrongTypedef<uint64_t, ConnectionIdType> {};

    struct ConnectionIdHash final {
        using is_transparent = void;
        using is_avalanching = void;

        auto operator()(ConnectionIdType const& x) const noexcept -> uint64_t {
            return ankerl::unordered_dense::detail::wyhash::hash(x.value);
        }
    };

    enum class ConnectError : uint_fast16_t {
        FAILED, // couldn't connect
        CLOSED, // closeConnections() was called, or the factory stopped
        QUITTING
    };

    namespace Detail {
        /// Shared by a ConnectionRef and the factory that created its connection
        template <typename NetworkInterfaceType>
        struct ConnectionState final {
            ScopedServiceProxy<NetworkInterfaceType*> connection{}; // empty until connected, and again once the connection is lost
            ServiceIdType service{0};
            ServiceIdType requester{0};
        };
    }

    /// Owns a connection made with IClientFactory::connect(), which is closed when this is destroyed.
    /// The connection can also go away by itself: when the peer closes it, after closeConnections() and when quitting. Requests waiting for a
    /// response then get an error. Check isOpen() after waiting for anything else, using a connection that isn't open terminates the program.
    /// Not thread-safe: use and destroy it on the thread of the requesting service.
    template <typename NetworkInterfaceType>
    class ConnectionRef final {
    public:
        ConnectionRef() noexcept = default;
        /// Used by factories
        explicit ConnectionRef(std::shared_ptr<Detail::ConnectionState<NetworkInterfaceType>> state) noexcept : _state(std::move(state)) {}
        ConnectionRef(ConnectionRef const &) = delete;
        ConnectionRef(ConnectionRef &&) noexcept = default;
        ConnectionRef &operator=(ConnectionRef const &) = delete;
        ConnectionRef &operator=(ConnectionRef &&o) noexcept {
            if(this != &o) {
                close();
                _state = std::move(o._state);
            }
            return *this;
        }
        ~ConnectionRef() {
            close();
        }

        [[nodiscard]] bool isOpen() const noexcept {
            return _state != nullptr && _state->connection != nullptr;
        }

        [[nodiscard]] NetworkInterfaceType *operator->() const noexcept {
            ICHOR_ASSERT_ALWAYS(isOpen(), "ConnectionRef used while its connection isn't open");
            return *_state->connection;
        }

        void close() noexcept {
            if(isOpen()) {
                GetThreadLocalEventQueue().template pushEvent<StopServiceEvent>(_state->requester, _state->service, true);
            }
            _state.reset();
        }

    private:
        std::shared_ptr<Detail::ConnectionState<NetworkInterfaceType>> _state{};
    };

    template <typename NetworkInterfaceType>
    class IClientFactory {
    public:
        /// Creates a connection and waits until it is connected. It isn't injected into requestingSvc, the returned ConnectionRef owns it.
        /// Waits for as long as the connection takes to connect or fail. If something else it requires isn't there, that is until
        /// closeConnections() or quitting.
        ///
        /// \param requestingSvc service requesting connection
        /// \param properties the same as for createNewConnection
        [[nodiscard]] virtual Task<tl::expected<ConnectionRef<NetworkInterfaceType>, ConnectError>> connect(NeverNull<IService*> requestingSvc, Properties properties) = 0;

        /// Closes the connections that requestingSvc made with connect(), and makes those still connecting return ConnectError::CLOSED. Call it
        /// from onStopRequested(): Ichor waits for the coroutines of a service before stopping it, including those waiting for a connection.
        virtual void closeConnections(NeverNull<IService*> requestingSvc) = 0;

        /// Create a new connection which will be injected as a dependency. The connection is only offered to requestingSvc and removed together with it, removeConnection removes it earlier.
        ///
        /// Common properties include Address, Port, NoDelay
        /// \param requestingSvc service requesting connection
        /// \param properties Properties relevant for the implementation
        /// \return id of new connection, to be used with removeConnection.
        virtual ConnectionIdType createNewConnection(NeverNull<IService*> requestingSvc, Properties properties) = 0;

        /// Removes connection
        /// \param requestingSvc service that originally requested connection
        /// \param connectionId Id returned from createNewConnection
        virtual void removeConnection(NeverNull<IService*> requestingSvc, ConnectionIdType connectionId) = 0;

    protected:
        ~IClientFactory() = default;
    };
}
