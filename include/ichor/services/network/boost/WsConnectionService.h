#pragma once

#include <ichor/event_queues/IBoostAsioQueue.h>
#include <ichor/services/network/IConnectionService.h>
#include <ichor/services/network/IHostService.h>
#include <ichor/services/logging/Logger.h>
#include <ichor/coroutines/AsyncManualResetEvent.h>
#include <boost/beast.hpp>
#include <boost/asio/spawn.hpp>
#include <boost/circular_buffer.hpp>
#include <ichor/ScopedServiceProxy.h>
#include <chrono>

namespace beast = boost::beast;         // from <boost/beast.hpp>
namespace http = beast::http;           // from <boost/beast/http.hpp>
namespace websocket = beast::websocket; // from <boost/beast/websocket.hpp>
namespace net = boost::asio;            // from <boost/asio.hpp>
using tcp = boost::asio::ip::tcp;       // from <boost/asio/ip/tcp.hpp>

namespace Ichor::Boost::v1 {
    namespace Detail {
        struct WsConnectionOutboxMessage final {
            std::vector<uint8_t> msg;
            AsyncManualResetEvent *evt;
            bool *success;
        };
    }

    /**
     * Service for managing a websocket connection
     *
     * Properties:
     * - "Address" std::string - What address to connect to (required if Socket is not present)
     * - "Port" uint16_t - What port to connect to (required if Socket is not present)
     * - "Socket" - The websocket stream of an accepted connection, given by WsHostService (required if Address/Port are not present)
     * - "Priority" uint64_t - What getPriority() returns until setPriority() is called (default 0)
     * - "IdleTimeoutMs" uint64_t - For clients: the connection is lost if nothing arrived from the server for this long, not even the answer to a
     *   ping sent halfway. 0 to never notice that (default: 300'000)
     */
    template <typename InterfaceT> requires DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
    class WsConnectionService final : public InterfaceT, public AdvancedService<WsConnectionService<InterfaceT>> {
    public:
        WsConnectionService(DependencyRegister &reg, Properties props);
        ~WsConnectionService() final = default;

        Task<tl::expected<void, Ichor::v1::IOError>> sendAsync(std::vector<uint8_t>&& msg) final;
        Task<tl::expected<void, Ichor::v1::IOError>> sendAsync(std::vector<std::vector<uint8_t>>&& msgs) final;
        void setPriority(uint64_t priority) final;
        uint64_t getPriority() final;

		[[nodiscard]] bool isClient() const noexcept final;
		void shutdownSend() final;
		void setReceiveHandler(std::function<void(std::span<uint8_t const>)>) final;
		void setCloseHandler(std::function<void()>) final;

    private:
        Task<tl::expected<void, StartError>> start() final;
        Task<void> stop() final;

        void addDependencyInstance(Ichor::ScopedServiceProxy<Ichor::v1::ILogger*> logger, IService &isvc);
        void removeDependencyInstance(Ichor::ScopedServiceProxy<Ichor::v1::ILogger*> logger, IService &isvc);

        void addDependencyInstance(Ichor::ScopedServiceProxy<Ichor::v1::IHostService*>, IService &isvc);
        void removeDependencyInstance(Ichor::ScopedServiceProxy<Ichor::v1::IHostService*>, IService &isvc);

        void addDependencyInstance(Ichor::ScopedServiceProxy<IBoostAsioQueue*> q, IService&);
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IBoostAsioQueue*> q, IService&);

        /// Nothing will be received anymore, calls the close handler the first time
        void connectionLost();

        friend DependencyRegister;
        friend DependencyManager;

        void fail(beast::error_code, char const* what);
        void accept(net::yield_context yield); // for when a new connection from WsHost is established
        void connect(net::yield_context yield); // for when connecting as a client
        void read(net::yield_context &yield);

        std::shared_ptr<websocket::stream<beast::tcp_stream>> _ws{};
        bool _socketTaken{}; // the Socket property of an accepted connection has been used
        uint64_t _priority{};
        std::chrono::milliseconds _idleTimeout{300'000};
        bool _connected{};
        bool _quit{};
        Ichor::ScopedServiceProxy<Ichor::v1::ILogger*> _logger {};
        Ichor::ScopedServiceProxy<IBoostAsioQueue*> _queue {};
        std::unique_ptr<net::strand<net::io_context::executor_type>> _strand{};
        std::atomic<int64_t> _finishedListenAndRead{};
        AsyncManualResetEvent _startStopEvent{};
        boost::circular_buffer<Detail::WsConnectionOutboxMessage> _outbox{10};
		std::vector<std::vector<uint8_t>> _queuedMessages{};
		std::function<void(std::span<uint8_t const>)> _recvHandler;
		std::function<void()> _closeHandler;
		bool _lost{};
    };
}
