// HttpConnectionService over real sockets, with a raw socket as server: what depends on when its responses arrive.
#include "Common.h"
#include "Support/LateServer.h"
#include "Support/TcpRelay.h"
#include <atomic>
#include <functional>
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/services/logging/LoggerFactory.h>
#include <ichor/services/logging/NullLogger.h>
#include <ichor/services/network/ClientFactory.h>
#include <ichor/services/network/http/HttpConnectionService.h>
#include <ichor/services/timer/TimerFactoryFactory.h>
#ifdef TEST_URING
#include <ichor/event_queues/IOUringQueue.h>
#include <ichor/services/network/tcp/IOUringTcpConnectionService.h>
#include <ichor/stl/LinuxUtils.h>
#define CONNIMPL IOUringTcpConnectionService
#else
#include <ichor/services/network/tcp/TcpConnectionService.h>
#define CONNIMPL TcpConnectionService
#endif

using namespace std::string_literals;

namespace {
    struct Outcome {
        std::atomic<uint32_t> succeeded{};
        std::atomic<uint32_t> failed{};
    };

    /// Sends requests one after the other once started
    class RequestingService final : public AdvancedService<RequestingService> {
    public:
        struct Config {
            Outcome *outcome{};
            uint32_t requests{1};
            bool again{}; // also when it is started again, with a new connection
        };

        RequestingService(DependencyRegister &reg, Properties props, Config config) : AdvancedService(std::move(props)), _config(config) {
            reg.registerDependency<IHttpConnectionService>(this, DependencyFlags::REQUIRED, getProperties());
        }
        ~RequestingService() final = default;

        Task<tl::expected<void, StartError>> start() final {
            if(std::exchange(_started, true) && !_config.again) {
                co_return {};
            }
            GetThreadLocalEventQueue().pushEvent<RunFunctionEventAsync>(getServiceId(), [this]() -> AsyncGenerator<IchorBehaviour> {
                for(uint32_t i = 0; i < _config.requests; i++) {
                    auto const response = co_await _connection->sendAsync(HttpMethod::get, "/", {}, {});
                    (response && response->status == HttpStatus::ok ? _config.outcome->succeeded : _config.outcome->failed)++;
                }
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
        bool _started{};
        Ichor::ScopedServiceProxy<IHttpConnectionService*> _connection{};
    };

    void waitUntil(std::function<bool()> const &condition) {
        auto const start = std::chrono::steady_clock::now();
        while(!condition()) {
            std::this_thread::sleep_for(1ms);
            REQUIRE(std::chrono::steady_clock::now() - start < 10s);
        }
    }

    /// \param quitWhen when to quit
    void sendRequests(uint16_t port, Outcome &outcome, uint32_t requests, std::function<bool()> const &quitWhen, bool again = false, uint64_t idleTimeoutMs = 300'000) {
        REQUIRE(port != 0);
#ifdef TEST_URING
        auto queue = std::make_unique<IOUringQueue>(500, 100'000'000);
#else
        auto queue = std::make_unique<PriorityQueue>();
#endif
        auto &dm = queue->getManager();
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#ifdef TEST_URING
            REQUIRE(queue->createEventLoop());
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<LoggerFactory<NullLogger>, ILoggerFactory>();
            dm.createServiceManager<TimerFactoryFactory>();
            dm.createServiceManager<ClientFactory<CONNIMPL<IClientConnectionService>, IClientConnectionService>, IClientFactory<IClientConnectionService>>();
            dm.createServiceManager<ClientFactory<HttpConnectionService, IHttpConnectionService>, IClientFactory<IHttpConnectionService>>();
            dm.createServiceManager<RequestingService>(RequestingService::Config{.outcome = &outcome, .requests = requests, .again = again}, Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(port)}, {"IdleTimeoutMs", Ichor::v1::make_any<uint64_t>(idleTimeoutMs)}});
            queue->start(CaptureSigInt);
        });

        waitForRunning(dm);
        waitUntil(quitWhen);
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        waitUntil([&]() { return !queue->is_running(); });
        t.join();
    }

    [[nodiscard]] bool isSupported() {
#ifdef TEST_URING
        auto const version = Ichor::v1::kernelVersion();
        REQUIRE(version);
        return *version >= v1::Version{.major = 5, .minor = 18, .patch = 0};
#else
        return true;
#endif
    }
}

TEST_CASE("HttpConnectionSocketTests: quitting waits for the response to a request") {
    if(!isSupported()) {
        SKIP("pushing events from other threads requires kernel 5.18");
    }
    // The connection receives with a timer, which usually was stopped too early, but not always: it isn't running while it receives
    for(uint32_t i = 0; i < 8; i++) {
        LateServer const server{[](std::string_view) { return LateServer::Reply{.data = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nhi", .delay = 150ms}; }};
        Outcome outcome{};
        sendRequests(server.port(), outcome, 1, [&]() { return server.isLate(); });
        REQUIRE(outcome.succeeded == 1);
    }
}

TEST_CASE("HttpConnectionSocketTests: requests fail when the server closes the connection") {
    if(!isSupported()) {
        SKIP("pushing events from other threads requires kernel 5.18");
    }
    Outcome outcome{};

    SECTION("without a response") {
        LateServer const server{[](std::string_view) { return LateServer::Reply{.close = true}; }};
        // The second one is sent while the connection is closed but still there
        sendRequests(server.port(), outcome, 2, [&]() { return outcome.failed == 2; });
        REQUIRE(outcome.succeeded == 0);
    }

    SECTION("halfway through a response") {
        LateServer const server{[](std::string_view) { return LateServer::Reply{.data = "HTTP/1.1 200 OK\r\nContent-Length: 200\r\n\r\nhi", .close = true}; }};
        sendRequests(server.port(), outcome, 1, [&]() { return outcome.failed == 1; });
    }

    SECTION("while quitting") {
        LateServer const server{[](std::string_view) { return LateServer::Reply{.delay = 150ms, .close = true}; }};
        sendRequests(server.port(), outcome, 1, [&]() { return server.isLate(); });
        REQUIRE(outcome.failed == 1);
    }

    SECTION("after a response") {
        LateServer const server{[](std::string_view) { return LateServer::Reply{.data = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nhi", .close = true}; }};
        sendRequests(server.port(), outcome, 2, [&]() { return outcome.failed == 1; });
        REQUIRE(outcome.succeeded == 1);
    }
}

TEST_CASE("HttpConnectionSocketTests: a service requiring a connection gets a new one") {
    if(!isSupported()) {
        SKIP("pushing events from other threads requires kernel 5.18");
    }
    Outcome outcome{};

    SECTION("when it is lost") {
        std::atomic<uint32_t> requests{};
        LateServer const server{[&requests](std::string_view) {
            if(++requests % 2 == 1) {
                return LateServer::Reply{.close = true};
            }
            return LateServer::Reply{.data = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nhi", .close = true};
        }};
        // Twice, also after a new one worked
        sendRequests(server.port(), outcome, 1, [&]() { return outcome.succeeded == 2; }, true);
        REQUIRE(outcome.failed == 2);
    }

    SECTION("when nothing is listening at first") {
        uint16_t port{};
        {
            LateServer const server{[](std::string_view) { return LateServer::Reply{}; }};
            port = server.port();
        }
        std::unique_ptr<LateServer> server{};
        auto const start = std::chrono::steady_clock::now();
        sendRequests(port, outcome, 1, [&]() {
            // Longer than a connection keeps trying itself
            if(server == nullptr && std::chrono::steady_clock::now() - start > 1500ms) {
                server = std::make_unique<LateServer>([](std::string_view) { return LateServer::Reply{.data = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nhi"}; }, port);
            }
            return outcome.succeeded == 1;
        });
    }

    SECTION("but quitting doesn't wait for it") {
        uint16_t port{};
        {
            LateServer const server{[](std::string_view) { return LateServer::Reply{}; }};
            port = server.port();
        }
        auto const start = std::chrono::steady_clock::now();
        sendRequests(port, outcome, 1, [&]() { return std::chrono::steady_clock::now() - start > 1500ms; });
        REQUIRE(std::chrono::steady_clock::now() - start < 3s);
    }
}

#ifdef __linux__
TEST_CASE("HttpConnectionSocketTests: a connection that goes silent is replaced") {
    if(!isSupported()) {
        SKIP("pushing events from other threads requires kernel 5.18");
    }
    Outcome outcome{};
    std::atomic<uint32_t> requests{};
    std::chrono::milliseconds firstDelay{};
    LateServer const server{[&](std::string_view) {
        return LateServer::Reply{.data = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nhi", .delay = requests++ == 0 ? firstDelay : 0ms};
    }};
    TcpRelay relay{server.port()};
    REQUIRE(relay.port() != 0);
    bool broken{};

    SECTION("while it isn't used") {
        tl::optional<std::chrono::steady_clock::time_point> answered{};
        sendRequests(relay.port(), outcome, 1, [&]() {
            if(!answered && outcome.succeeded == 1) {
                answered = std::chrono::steady_clock::now();
            }
            // It stays when it isn't used but still works
            if(answered && !broken && std::chrono::steady_clock::now() - *answered > 3s) {
                REQUIRE(outcome.succeeded == 1);
                relay.breakConnection(TcpRelay::Break::SILENCE);
                broken = true;
            }
            return outcome.succeeded == 2;
        }, true, 1'000);
        REQUIRE(outcome.failed == 0);
    }

    SECTION("while waiting for a response") {
        firstDelay = 200ms;
        sendRequests(relay.port(), outcome, 1, [&]() {
            if(!broken && server.isLate()) {
                relay.breakConnection(TcpRelay::Break::SILENCE);
                broken = true;
            }
            return outcome.succeeded == 1;
        }, true, 1'000);
        REQUIRE(outcome.failed == 1);
    }

    SECTION("before sending a request") {
        relay.breakConnection(TcpRelay::Break::SILENCE_WITH_ANSWER);
        // One that succeeds and one that fails, and then two over the new connection
        sendRequests(relay.port(), outcome, 2, [&]() { return outcome.succeeded == 3; }, true, 1'000);
        REQUIRE(outcome.failed == 1);
    }
}

TEST_CASE("HttpConnectionSocketTests: connecting to a host that doesn't answer doesn't block the queue") {
    if(!isSupported()) {
        SKIP("pushing events from other threads requires kernel 5.18");
    }
    // Linux ignores connection requests when the backlog is full
    int const server = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(addr);
    REQUIRE(::bind(server, reinterpret_cast<sockaddr *>(&addr), len) == 0);
    REQUIRE(::listen(server, 0) == 0);
    REQUIRE(::getsockname(server, reinterpret_cast<sockaddr *>(&addr), &len) == 0);
    std::array<int, 4> clients{};
    for(auto &client : clients) {
        client = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        static_cast<void>(::connect(client, reinterpret_cast<sockaddr *>(&addr), len));
    }

    Outcome outcome{};
    auto const start = std::chrono::steady_clock::now();
    sendRequests(ntohs(addr.sin_port), outcome, 1, [&]() { return std::chrono::steady_clock::now() - start > 300ms; });
    REQUIRE(outcome.succeeded == 0);
    REQUIRE(std::chrono::steady_clock::now() - start < 8s);

    for(int const client : clients) {
        ::close(client);
    }
    ::close(server);
}
#endif
