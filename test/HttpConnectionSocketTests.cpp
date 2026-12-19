// HttpConnectionService over real sockets, with a raw socket as server: what depends on when its responses arrive.
#include "Common.h"
#include "Support/LateServer.h"
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/services/logging/LoggerFactory.h>
#include <ichor/services/logging/NullLogger.h>
#include <ichor/services/network/ClientFactory.h>
#include <ichor/services/network/http/HttpConnectionService.h>
#include <ichor/services/network/tcp/TcpConnectionService.h>
#include <ichor/services/timer/TimerFactoryFactory.h>

using namespace std::string_literals;

namespace {
    /// Sends a request once started
    class RequestingService final : public AdvancedService<RequestingService> {
    public:
        struct Config {
            bool *received{};
        };

        RequestingService(DependencyRegister &reg, Properties props, Config config) : AdvancedService(std::move(props)), _config(config) {
            reg.registerDependency<IHttpConnectionService>(this, DependencyFlags::REQUIRED, getProperties());
        }
        ~RequestingService() final = default;

        Task<tl::expected<void, StartError>> start() final {
            GetThreadLocalEventQueue().pushEvent<RunFunctionEventAsync>(getServiceId(), [this]() -> AsyncGenerator<IchorBehaviour> {
                auto const response = co_await _connection->sendAsync(HttpMethod::get, "/", {}, {});
                *_config.received = response && response->status == HttpStatus::ok;
                co_return {};
            });
            co_return {};
        }

        void addDependencyInstance(Ichor::ScopedServiceProxy<IHttpConnectionService*> connection, IService &) {
            _connection = std::move(connection);
        }
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IHttpConnectionService*>, IService &) {
            _connection = nullptr;
        }

    private:
        Config _config;
        Ichor::ScopedServiceProxy<IHttpConnectionService*> _connection{};
    };
}

TEST_CASE("HttpConnectionSocketTests: quitting waits for the response to a request") {
    // The connection receives with a timer, which usually was stopped too early, but not always: it isn't running while it receives
    for(uint32_t i = 0; i < 8; i++) {
        LateServer const server{[](std::string_view) { return LateServer::Reply{.data = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nhi", .delay = 150ms}; }};
        REQUIRE(server.port() != 0);
        auto queue = std::make_unique<PriorityQueue>();
        auto &dm = queue->getManager();
        bool received{};
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<LoggerFactory<NullLogger>, ILoggerFactory>();
            dm.createServiceManager<TimerFactoryFactory>();
            dm.createServiceManager<ClientFactory<TcpConnectionService<IClientConnectionService>, IClientConnectionService>, IClientFactory<IClientConnectionService>>();
            dm.createServiceManager<ClientFactory<HttpConnectionService, IHttpConnectionService>, IClientFactory<IHttpConnectionService>>();
            dm.createServiceManager<RequestingService>(RequestingService::Config{&received}, Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(server.port())}});
            queue->start(CaptureSigInt);
        });

        auto start = std::chrono::steady_clock::now();
        while(!server.isLate()) {
            std::this_thread::sleep_for(1ms);
            REQUIRE(std::chrono::steady_clock::now() - start < 10s);
        }
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        start = std::chrono::steady_clock::now();
        while(queue->is_running()) {
            std::this_thread::sleep_for(1ms);
            REQUIRE(std::chrono::steady_clock::now() - start < 10s);
        }
        t.join();
        REQUIRE(received);
    }
}
