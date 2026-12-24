#ifdef ICHOR_USE_HIREDIS

#include "Common.h"
#include <ichor/services/clock/ChronoClock.h>
#include <ichor/event_queues/CondVarQueue.h>
#include <ichor/services/logging/LoggerFactory.h>
#include <ichor/services/redis/HiredisService.h>
#include <ichor/services/timer/TimerFactoryFactory.h>
#include <ichor/services/logging/CoutLogger.h>
#include <ichor/events/RunFunctionEvent.h>
#include "TestServices/RedisUsingService.h"
#include "Support/LateServer.h"

#ifdef ICHOR_USE_SPDLOG
#include <ichor/services/logging/SpdlogLogger.h>
#define LOGGER_TYPE SpdlogLogger
#else
#include <ichor/services/logging/CoutLogger.h>
#define LOGGER_TYPE CoutLogger
#endif

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <atomic>

using namespace Ichor;

namespace {
    /// Accepts connections (the kernel does) but doesn't answer, except once with answerInfoOnce()
    class SilentServer final {
    public:
        SilentServer() : _fd(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)) {
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            socklen_t len = sizeof(addr);
            REQUIRE(_fd >= 0);
            REQUIRE(::bind(_fd, reinterpret_cast<sockaddr *>(&addr), len) == 0);
            REQUIRE(::listen(_fd, 16) == 0);
            REQUIRE(::getsockname(_fd, reinterpret_cast<sockaddr *>(&addr), &len) == 0);
            _port = ntohs(addr.sin_port);
        }
        ~SilentServer() {
            ::close(_fd);
        }
        SilentServer(SilentServer const &) = delete;
        SilentServer(SilentServer &&) = delete;
        SilentServer &operator=(SilentServer const &) = delete;
        SilentServer &operator=(SilentServer &&) = delete;

        [[nodiscard]] uint16_t port() const noexcept {
            return _port;
        }
        /// Whether there is a connection that nothing accepted
        [[nodiscard]] bool hasConnection(int timeoutMs = 0) const {
            pollfd p{.fd = _fd, .events = POLLIN, .revents = 0};
            return ::poll(&p, 1, timeoutMs) == 1;
        }
        [[nodiscard]] bool answered() const noexcept {
            return _answered;
        }
        /// Answers the INFO of the first connection and closes it
        void answerInfoOnce() const {
            if(!hasConnection(10'000)) {
                return;
            }
            int const client = ::accept(_fd, nullptr, nullptr);
            pollfd p{.fd = client, .events = POLLIN, .revents = 0};
            std::array<char, 256> request{};
            if(::poll(&p, 1, 10'000) == 1 && ::recv(client, request.data(), request.size(), 0) > 0) {
                std::string_view constexpr reply = "$19\r\nredis_version:7.0.0\r\n";
                _answered = ::send(client, reply.data(), reply.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(reply.size());
                // Time to become started, before losing the connection
                std::this_thread::sleep_for(std::chrono::milliseconds{200});
            }
            ::close(client);
        }

    private:
        int _fd;
        uint16_t _port{};
        mutable std::atomic<bool> _answered{};
    };

    /// Gets a key once started
    class GettingService final : public AdvancedService<GettingService> {
    public:
        struct Config {
            std::string *value{};
        };

        GettingService(DependencyRegister &reg, Properties props, Config config) : AdvancedService(std::move(props)), _config(config) {
            reg.registerDependency<IRedis>(this, DependencyFlags::REQUIRED);
        }
        ~GettingService() final = default;

        Task<tl::expected<void, StartError>> start() final {
            GetThreadLocalEventQueue().pushEvent<RunFunctionEventAsync>(getServiceId(), [this]() -> AsyncGenerator<IchorBehaviour> {
                auto const reply = co_await _redis->get("key");
                if(reply && reply->value) {
                    *_config.value = *reply->value;
                }
                co_return {};
            });
            co_return {};
        }

        void addDependencyInstance(Ichor::ScopedServiceProxy<IRedis*> redis, IService &) {
            _redis = std::move(redis);
        }
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IRedis*>, IService &) {
            _redis = nullptr;
        }

    private:
        Config _config;
        Ichor::ScopedServiceProxy<IRedis*> _redis{};
    };
}

TEST_CASE("RedisTests") {
    SECTION("Set/get") {
        auto queue = std::make_unique<CondVarQueue>();
        auto &dm = queue->getManager();

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>(Properties{{"LogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}}, std::chrono::milliseconds(1));
            dm.createServiceManager<ChronoClock, IClock>();
#ifdef ICHOR_USE_SPDLOG
            dm.createServiceManager<SpdlogSharedService, ISpdlogSharedService>();
#endif
            dm.createServiceManager<LoggerFactory<LOGGER_TYPE>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}});
            dm.createServiceManager<HiredisService, IRedis>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1")}, {"Port", Ichor::v1::make_any<uint16_t>(static_cast<uint16_t>(6379))}, {"PollIntervalMs", Ichor::v1::make_any<uint64_t>(1ul)}, {"TimeoutMs", Ichor::v1::make_any<uint64_t>(1'000ul)}, {"Debug", Ichor::v1::make_any<bool>(true)}});
            dm.createServiceManager<RedisUsingService>();
            dm.createServiceManager<TimerFactoryFactory>();

            queue->start(CaptureSigInt);
        });

        t.join();
    }

    // Other ways in which a connection isn't there (yet): a server that refuses, one that never answers, and losing it once started
    auto const quitsSoon = [](uint16_t port, ServiceState expected, std::function<bool()> const &ready) {
        auto queue = std::make_unique<CondVarQueue>();
        auto &dm = queue->getManager();
        ServiceIdType redisId{};

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<ChronoClock, IClock>();
            dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>();
            redisId = dm.createServiceManager<HiredisService, IRedis>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1")}, {"Port", Ichor::v1::make_any<uint16_t>(port)}, {"TimeoutMs", Ichor::v1::make_any<uint64_t>(60'000ul)}})->getServiceId();
            dm.createServiceManager<TimerFactoryFactory>();

            queue->start(CaptureSigInt);
        });

        std::atomic<ServiceState> state{};
        bool isReady{};
        for(auto const until = std::chrono::steady_clock::now() + std::chrono::seconds{10}; !(state == expected && isReady) && std::chrono::steady_clock::now() < until;) {
            queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
                auto const svc = dm.getIService(redisId);
                state = svc ? (*svc)->getServiceState() : ServiceState::UNINSTALLED;
            });
            runForOrQueueEmpty(dm);
            isReady = isReady || ready();
            std::this_thread::sleep_for(std::chrono::milliseconds{5});
        }

        auto const start = std::chrono::steady_clock::now();
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        t.join();
        REQUIRE(state == expected);
        REQUIRE(isReady);
        REQUIRE(std::chrono::steady_clock::now() - start < std::chrono::seconds{20});
    };

    SECTION("Quitting while the server refuses connections") {
        // Nothing listens on port 1
        quitsSoon(1, ServiceState::STARTING, []() { return true; });
    }

    SECTION("Quitting while the server doesn't answer") {
        SilentServer const server{};
        quitsSoon(server.port(), ServiceState::STARTING, [&]() { return server.hasConnection(); });
    }

    SECTION("Quitting while reconnecting") {
        SilentServer const server{};
        std::thread answersOnce([&]() { server.answerInfoOnce(); });
        quitsSoon(server.port(), ServiceState::ACTIVE, [&]() { return server.answered() && server.hasConnection(); });
        answersOnce.join();
    }

    SECTION("Quitting waits for the reply to a command") {
        // HiredisService polls for replies with a timer, also when the service that waits for one has to stop
        LateServer const server{[](std::string_view request) {
            if(request.find("INFO") != std::string_view::npos) {
                return LateServer::Reply{.data = "$19\r\nredis_version:7.0.0\r\n", .delay = {}};
            }
            return LateServer::Reply{.data = "$5\r\nvalue\r\n", .delay = std::chrono::milliseconds{200}};
        }};
        REQUIRE(server.port() != 0);
        auto queue = std::make_unique<CondVarQueue>();
        auto &dm = queue->getManager();
        std::string value{};
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<ChronoClock, IClock>();
            dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>();
            dm.createServiceManager<HiredisService, IRedis>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1")}, {"Port", Ichor::v1::make_any<uint16_t>(server.port())}});
            dm.createServiceManager<GettingService>(GettingService::Config{&value});
            dm.createServiceManager<TimerFactoryFactory>();
            queue->start(CaptureSigInt);
        });

        auto start = std::chrono::steady_clock::now();
        while(!server.isLate()) {
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
            REQUIRE(std::chrono::steady_clock::now() - start < std::chrono::seconds{10});
        }
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        start = std::chrono::steady_clock::now();
        while(queue->is_running()) {
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
            REQUIRE(std::chrono::steady_clock::now() - start < std::chrono::seconds{10});
        }
        t.join();
        REQUIRE(value == "value");
    }
}

#else

#include "Common.h"

TEST_CASE("RedisTests") {
    SECTION("Empty Test so that Catch2 exits with 0") {
        REQUIRE(true);
    }
}

#endif

