// ClientFactory giving a service that requires a websocket connection a new one, over real sockets. Only built with ICHOR_USE_BOOST_BEAST.
#include "Common.h"
#include "Support/FreePort.h"
#include "Support/TcpRelay.h"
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

    struct Program {
        IEventQueue &queue;
        DependencyManager &dm;
        Counts &counts;
        Properties const &clientAddress;
        std::function<void()> startHost;
        std::function<void()> stopHost;
    };

    [[nodiscard]] Properties addressOf(uint16_t port) {
        return Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(port)}};
    }

    /// Runs a ConnectedService that connects to clientPort, calls fn on the test's thread and quits
    void withConnectedService(uint16_t clientPort, uint16_t hostPort, std::function<void(Program &)> const &fn) {
        using ConnectionFactory = ClientFactory<Ichor::Boost::v1::WsConnectionService<IClientConnectionService>, IClientConnectionService>;

        Properties const clientAddress = addressOf(clientPort);
        Counts counts{};
        ServiceIdType hostId{0}; // only used on the queue's thread
        auto queue = std::make_unique<BoostAsioQueue>();
        auto &dm = queue->getManager();
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<LoggerFactory<NullLogger>, ILoggerFactory>();
            dm.createServiceManager<TimerFactoryFactory>();
            dm.createServiceManager<ConnectionFactory, IClientFactory<IClientConnectionService>>();
            dm.createServiceManager<ConnectedService>(ConnectedService::Config{.counts = &counts}, Properties{clientAddress});
            queue->start(CaptureSigInt);
        });
        waitForRunning(dm);

        Program program{
            .queue = *queue,
            .dm = dm,
            .counts = counts,
            .clientAddress = clientAddress,
            .startHost = [&]() {
                queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
                    hostId = dm.createServiceManager<Ichor::Boost::v1::WsHostService, IHostService>(addressOf(hostPort))->getServiceId();
                });
            },
            .stopHost = [&]() {
                queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
                    queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, hostId, true);
                });
            },
        };
        fn(program);

        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        waitUntil("the queue to stop", [&]() { return !queue->is_running(); });
        t.join();
    }
}

TEST_CASE("WsReconnectTests: a service requiring a websocket connection gets a new one") {
    auto const hostPort = freeTcpPort();

    SECTION("when nothing is listening at first") {
        withConnectedService(hostPort, hostPort, [](Program &program) {
            // One that isn't replaced, and that keeps trying as long as the first one of the service does
            std::atomic<bool> connectionFailed{};
            program.queue.pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
                auto const connection = program.dm.createServiceManager<Ichor::Boost::v1::WsConnectionService<IClientConnectionService>, IConnectionService>(Properties{program.clientAddress})->getServiceId();
                auto const started = co_await program.dm.waitForServiceStarted(connection);
                connectionFailed = !started;
                co_return {};
            });
            waitUntil("connecting to fail", [&]() { return connectionFailed.load(); });
            std::this_thread::sleep_for(100ms);
            REQUIRE(program.counts.started == 0);
            program.startHost();
            waitUntil("a connection", [&]() { return program.counts.started == 1; });
            REQUIRE(program.counts.stopped == 0);
        });
    }

    SECTION("when the server closes it") {
        withConnectedService(hostPort, hostPort, [](Program &program) {
            program.startHost();
            // Twice, also after a new one worked
            for(uint32_t i = 1; i <= 2; i++) {
                waitUntil("a connection", [&]() { return program.counts.started == i; });
                program.stopHost();
                waitUntil("the connection to be lost", [&]() { return program.counts.stopped == i; });
                program.startHost();
            }
            waitUntil("the last connection", [&]() { return program.counts.started == 3; });
        });
    }

    // Without a websocket close, like a server that crashed
    auto const breakConnections = [hostPort](TcpRelay::Break how) {
        TcpRelay relay{hostPort};
        REQUIRE(relay.port() != 0);
        withConnectedService(relay.port(), hostPort, [&](Program &program) {
            program.startHost();
            for(uint32_t i = 1; i <= 2; i++) {
                waitUntil("a connection", [&]() { return program.counts.started == i; });
                relay.breakConnection(how);
                waitUntil("the connection to be lost", [&]() { return program.counts.stopped == i; });
            }
            waitUntil("the last connection", [&]() { return program.counts.started == 3; });
        });
    };

    SECTION("when it ends without a close") {
        breakConnections(TcpRelay::Break::END);
    }

    SECTION("when it is reset") {
        breakConnections(TcpRelay::Break::RESET);
    }
}
