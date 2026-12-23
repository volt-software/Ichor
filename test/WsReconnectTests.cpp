// ClientFactory giving a service that requires a websocket connection a new one, over real sockets. Only built with ICHOR_USE_BOOST_BEAST.
#include "Common.h"
#include "Support/FreePort.h"
#include <atomic>
#include <functional>
#include <ichor/event_queues/BoostAsioQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/services/logging/LoggerFactory.h>
#include <ichor/services/logging/NullLogger.h>
#include <ichor/services/network/ClientFactory.h>
#include <ichor/services/network/boost/WsConnectionService.h>
#include <ichor/services/network/boost/WsHostService.h>
#include <ichor/services/timer/TimerFactoryFactory.h>

using namespace std::string_literals;

namespace {
    struct Counts {
        std::atomic<uint32_t> started{};
        std::atomic<uint32_t> stopped{};
    };

    /// Runs only while it has a connection
    class ConnectedService final : public AdvancedService<ConnectedService> {
    public:
        struct Config {
            Counts *counts{};
        };

        ConnectedService(DependencyRegister &reg, Properties props, Config config) : AdvancedService(std::move(props)), _config(config) {
            reg.registerDependency<IClientConnectionService>(this, DependencyFlags::REQUIRED, getProperties());
        }
        ~ConnectedService() final = default;

        void addDependencyInstance(Ichor::ScopedServiceProxy<IClientConnectionService*>, IService &) {}
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IClientConnectionService*>, IService &) {}

    private:
        Task<tl::expected<void, StartError>> start() final {
            _config.counts->started++;
            co_return {};
        }
        Task<void> stop() final {
            _config.counts->stopped++;
            co_return;
        }

        Config _config;
    };

    void waitUntil(std::string_view what, std::function<bool()> const &condition) {
        INFO("waiting for " << what);
        auto const start = std::chrono::steady_clock::now();
        while(!condition()) {
            std::this_thread::sleep_for(1ms);
            REQUIRE(std::chrono::steady_clock::now() - start < 15s);
        }
    }
}

TEST_CASE("WsReconnectTests: a service requiring a websocket connection gets a new one") {
    using ConnectionFactory = ClientFactory<Ichor::Boost::v1::WsConnectionService<IClientConnectionService>, IClientConnectionService>;

    Properties const address{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(freeTcpPort())}};
    Counts counts{};
    std::atomic<bool> connectionFailed{};
    ServiceIdType hostId{0}; // only used on the queue's thread
    auto queue = std::make_unique<BoostAsioQueue>();
    auto &dm = queue->getManager();
    Ichor::v1::Detail::_local_dm = nullptr;

    auto const startHost = [&]() {
        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            hostId = dm.createServiceManager<Ichor::Boost::v1::WsHostService, IHostService>(Properties{address})->getServiceId();
        });
    };

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<NullLogger>, ILoggerFactory>();
        dm.createServiceManager<TimerFactoryFactory>();
        dm.createServiceManager<ConnectionFactory, IClientFactory<IClientConnectionService>>();
        dm.createServiceManager<ConnectedService>(ConnectedService::Config{.counts = &counts}, Properties{address});
        queue->start(CaptureSigInt);
    });
    waitForRunning(dm);

    SECTION("when nothing is listening at first") {
        // One that isn't replaced, and that keeps trying as long as the first one of the service does
        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
            auto const connection = dm.createServiceManager<Ichor::Boost::v1::WsConnectionService<IClientConnectionService>, IConnectionService>(Properties{address})->getServiceId();
            auto const started = co_await dm.waitForServiceStarted(connection);
            connectionFailed = !started;
            co_return {};
        });
        waitUntil("connecting to fail", [&]() { return connectionFailed.load(); });
        std::this_thread::sleep_for(100ms);
        REQUIRE(counts.started == 0);
        startHost();
        waitUntil("a connection", [&]() { return counts.started == 1; });
        REQUIRE(counts.stopped == 0);
    }

    SECTION("when the server closes it") {
        startHost();
        // Twice, also after a new one worked
        for(uint32_t i = 1; i <= 2; i++) {
            waitUntil("a connection", [&]() { return counts.started == i; });
            queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
                queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, hostId, true);
            });
            waitUntil("the connection to be lost", [&]() { return counts.stopped == i; });
            startHost();
        }
        waitUntil("the last connection", [&]() { return counts.started == 3; });
    }

    queue->pushEvent<QuitEvent>(ServiceIdType{0});
    waitUntil("the queue to stop", [&]() { return !queue->is_running(); });
    t.join();
}
