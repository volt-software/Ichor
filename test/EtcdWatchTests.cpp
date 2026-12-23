// The connections that watches of the etcd v2 service open for themselves: what happens when several open at once, and when opening one fails.
// With a fake TCP connection as server, so these don't need etcd.
#include "Common.h"
#include <ichor/coroutines/AsyncManualResetEvent.h>
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/services/etcd/EtcdV2Service.h>
#include <ichor/services/logging/LoggerFactory.h>
#include <ichor/services/logging/NullLogger.h>
#include <ichor/services/network/ClientFactory.h>
#include <ichor/services/network/http/HttpConnectionService.h>
#include <ichor/services/timer/TimerFactoryFactory.h>
#include <algorithm>
#include <map>

using namespace std::string_literals;
using Ichor::Etcdv2::v1::EtcdError;
using Ichor::Etcdv2::v1::EtcdReply;
using Ichor::Etcdv2::v1::EtcdService;
using Ichor::Etcdv2::v1::IEtcd;

namespace {
    using Results = std::map<std::string, tl::expected<std::string, EtcdError>>;

    /// What happens to the connections, by the order in which they start. The first one is the main connection of the etcd service.
    struct Network final {
        std::vector<size_t> failing{};
        std::vector<size_t> neverConnecting{};
        size_t together{}; // connecting, except for the main connection, only finishes once this many have started
        size_t started{};
        AsyncManualResetEvent allStarted{};
        std::atomic<bool> unanswered{}; // got a request for a key starting with "silent", which isn't answered
        std::atomic<bool> connecting{}; // one of neverConnecting started
        std::atomic<bool> watchesFinished{};
        AsyncManualResetEvent stopConnecting{};
        ServiceIdType silentConnection{0};
        bool reconnects{}; // with timers, and then only the first connection gets lost
        std::atomic<uint32_t> replies{};
    };
    Network *network{};

    /// Answers a GET of a key with the key itself as value
    class FakeServerConnection final : public IClientConnectionService, public AdvancedService<FakeServerConnection> {
    public:
        FakeServerConnection(DependencyRegister &, Properties props) : AdvancedService(std::move(props)) {}
        ~FakeServerConnection() final = default;

        Task<tl::expected<void, IOError>> sendAsync(std::vector<uint8_t> &&msg) final {
            std::string_view const request{reinterpret_cast<char const *>(msg.data()), msg.size()};
            constexpr std::string_view prefix = "GET /v2/keys/";
            std::string const key{request.substr(prefix.size(), request.find('?') - prefix.size())};
            if(key.starts_with("silent")) {
                network->silentConnection = getServiceId();
                network->unanswered = true;
                co_return {};
            }
            GetThreadLocalEventQueue().pushEvent<RunFunctionEvent>(getServiceId(), [this, key]() {
                if(key.starts_with("lost") && (!network->reconnects || network->started == 1)) {
                    // Like a peer closing the connection
                    GetThreadLocalEventQueue().pushEvent<StopServiceEvent>(getServiceId(), getServiceId(), true);
                    _closeHandler();
                    return;
                }
                auto const body = fmt::format(R"({{"action":"get","node":{{"key":"/{}","value":"{}"}}}})", key, key);
                auto const response = fmt::format("HTTP/1.1 200 OK\r\nContent-Length: {}\r\n\r\n{}", body.size(), body);
                _receiveHandler({reinterpret_cast<uint8_t const *>(response.data()), response.size()});
            });
            co_return {};
        }
        Task<tl::expected<void, IOError>> sendAsync(std::vector<std::vector<uint8_t>> &&) final {
            co_return tl::unexpected(IOError::NOT_SUPPORTED);
        }
        void setPriority(uint64_t) final {}
        uint64_t getPriority() final {
            return INTERNAL_EVENT_PRIORITY;
        }
        [[nodiscard]] bool isClient() const noexcept final {
            return true;
        }
        void shutdownSend() final {}
        void setReceiveHandler(std::function<void(std::span<uint8_t const>)> handler) final {
            _receiveHandler = std::move(handler);
        }
        void setCloseHandler(std::function<void()> handler) final {
            _closeHandler = std::move(handler);
        }

    private:
        Task<tl::expected<void, StartError>> start() final {
            auto const index = network->started++;
            if(network->started >= network->together) {
                network->allStarted.set();
            }
            if(index != 0) {
                co_await network->allStarted;
            }
            if(std::ranges::find(network->failing, index) != network->failing.end()) {
                co_return tl::unexpected(StartError::FAILED);
            }
            if(std::ranges::find(network->neverConnecting, index) != network->neverConnecting.end()) {
                network->connecting = true;
                co_await network->stopConnecting;
                co_return tl::unexpected(StartError::FAILED);
            }
            co_return {};
        }

        std::function<void(std::span<uint8_t const>)> _receiveHandler{};
        std::function<void()> _closeHandler{};
    };

    /// Watches the keys of every list one after the other, all lists at the same time. Just gets those containing "get", with the main connection.
    class WatchingService final : public AdvancedService<WatchingService> {
    public:
        struct Config {
            std::vector<std::vector<std::string>> watches{};
            Results *results{};
            std::atomic<size_t> *finished{};
        };

        WatchingService(DependencyRegister &reg, Properties props, Config config) : AdvancedService(std::move(props)), _config(std::move(config)) {
            reg.registerDependency<IEtcd>(this, DependencyFlags::REQUIRED);
        }
        ~WatchingService() final = default;

        void addDependencyInstance(Ichor::ScopedServiceProxy<IEtcd*> etcd, IService &) {
            _etcd = std::move(etcd);
        }
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IEtcd*>, IService &) {
            _etcd = nullptr;
        }

    private:
        Task<tl::expected<void, StartError>> start() final {
            for(size_t i = 0; i < _config.watches.size(); i++) {
                GetThreadLocalEventQueue().pushEvent<RunFunctionEventAsync>(getServiceId(), [this, i]() -> AsyncGenerator<IchorBehaviour> {
                    for(auto const &key : _config.watches[i]) {
                        auto const reply = co_await _etcd->get(key, false, false, key.find("get") == std::string::npos, {});
                        if(reply) {
                            _config.results->insert_or_assign(key, reply->node->value.value());
                            network->replies++;
                        } else {
                            _config.results->insert_or_assign(key, tl::unexpected(reply.error()));
                        }
                        _config.finished->fetch_add(1);
                    }
                    network->watchesFinished = true;
                    co_return {};
                });
            }
            co_return {};
        }

        Config _config;
        Ichor::ScopedServiceProxy<IEtcd*> _etcd{};
    };

    void waitUntil(std::string_view what, std::function<bool()> const &condition) {
        INFO("waiting for " << what);
        auto const start = std::chrono::steady_clock::now();
        while(!condition()) {
            std::this_thread::sleep_for(1ms);
            REQUIRE(std::chrono::steady_clock::now() - start < 3s);
        }
    }

    /// \param interrupt called on the test's thread once everything runs, with the id of the etcd service
    Results watch(Network &net, std::vector<std::vector<std::string>> watches, std::function<void(IEventQueue &, ServiceIdType)> const &interrupt = {}) {
        network = &net;
        size_t amount{};
        for(auto const &keys : watches) {
            amount += keys.size();
        }

        Results results{};
        std::atomic<size_t> finished{};
        ServiceIdType etcdId{0};
        auto queue = std::make_unique<PriorityQueue>();
        auto &dm = queue->getManager();
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
            Properties const address{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(static_cast<uint16_t>(2379))}};
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<LoggerFactory<NullLogger>, ILoggerFactory>();
            dm.createServiceManager<ClientFactory<FakeServerConnection, IClientConnectionService>, IClientFactory<IClientConnectionService>>();
            dm.createServiceManager<ClientFactory<HttpConnectionService, IHttpConnectionService>, IClientFactory<IHttpConnectionService>>();
            if(net.reconnects) {
                dm.createServiceManager<TimerFactoryFactory>();
            }
            etcdId = dm.createServiceManager<EtcdService, IEtcd>(Properties{address})->getServiceId();
            dm.createServiceManager<WatchingService>(WatchingService::Config{.watches = std::move(watches), .results = &results, .finished = &finished});
            queue->start(DoNotCaptureSigInt);
        });

        waitForRunning(dm);
        if(interrupt) {
            interrupt(*queue, etcdId);
        }
        waitUntil("all watches to finish", [&]() { return finished >= amount; });
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        waitUntil("the queue to stop", [&]() { return !queue->is_running(); });
        t.join();
        return results;
    }
}

TEST_CASE("EtcdWatchTests: watches started at the same time each get their own connection") {
    Network net{.together = 4};
    auto const results = watch(net, {{"a"}, {"b"}, {"c"}});

    REQUIRE(results.size() == 3);
    for(auto const &[key, value] : results) {
        REQUIRE(value == key);
    }
    REQUIRE(net.started == 4);
}

TEST_CASE("EtcdWatchTests: a watch whose connection fails returns an error, the next one works") {
    Network net{.failing = {1}};
    auto const results = watch(net, {{"a", "b"}});

    REQUIRE(results.at("a").error() == EtcdError::HTTP_SEND_ERROR);
    REQUIRE(results.at("b") == "b");
}

TEST_CASE("EtcdWatchTests: a watch whose connection is lost returns an error") {
    Network net{};
    auto const results = watch(net, {{"silent", "a"}}, [&](IEventQueue &queue, ServiceIdType) {
        waitUntil("the watch", [&]() { return net.unanswered.load(); });
        queue.pushEvent<StopServiceEvent>(ServiceIdType{0}, net.silentConnection, true);
    });

    REQUIRE(results.at("silent").error() == EtcdError::HTTP_SEND_ERROR);
    REQUIRE(results.at("a") == "a");
}

TEST_CASE("EtcdWatchTests: requests return an error when their connection is lost") {
    Network net{};

    SECTION("the one of a watch") {
        auto const results = watch(net, {{"lost", "a", "get"}});
        REQUIRE(results.at("lost").error() == EtcdError::HTTP_SEND_ERROR);
        REQUIRE(results.at("a") == "a");
        REQUIRE(results.at("get") == "get");
    }

    SECTION("the main one") {
        auto const results = watch(net, {{"lost_get", "get"}});
        REQUIRE(results.at("lost_get").error() == EtcdError::HTTP_SEND_ERROR);
        REQUIRE(results.at("get").error() == EtcdError::HTTP_SEND_ERROR);
    }

    SECTION("the main one, which is replaced") {
        net.reconnects = true;
        auto const results = watch(net, {{"lost_get"}}, [&](IEventQueue &, ServiceIdType) {
            waitUntil("a reply over a new connection", [&]() { return net.replies == 1; });
        });
        REQUIRE(net.started == 2);
        REQUIRE(results.at("lost_get") == "lost_get");
    }
}

TEST_CASE("EtcdWatchTests: stopping doesn't wait for a watch") {
    Network net{};

    SECTION("that waits for a change, stopping the service") {
        auto const results = watch(net, {{"silent"}}, [&](IEventQueue &queue, ServiceIdType etcdId) {
            waitUntil("the watch", [&]() { return net.unanswered.load(); });
            queue.pushEvent<StopServiceEvent>(ServiceIdType{0}, etcdId);
        });
        REQUIRE(results.at("silent").error() == EtcdError::HTTP_SEND_ERROR);
    }

    SECTION("that waits for a change, quitting") {
        auto const results = watch(net, {{"silent"}}, [&](IEventQueue &queue, ServiceIdType) {
            waitUntil("the watch", [&]() { return net.unanswered.load(); });
            queue.pushEvent<QuitEvent>(ServiceIdType{0});
        });
        REQUIRE(results.at("silent").error() == EtcdError::HTTP_SEND_ERROR);
    }

    SECTION("that is connecting") {
        net.neverConnecting = {1};
        auto const results = watch(net, {{"a"}}, [&](IEventQueue &queue, ServiceIdType etcdId) {
            waitUntil("the connection", [&]() { return net.connecting.load(); });
            queue.pushEvent<StopServiceEvent>(ServiceIdType{0}, etcdId);
            waitUntil("the watch to finish", [&]() { return net.watchesFinished.load(); });
            // The start() of a service can't be interrupted
            queue.pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() { net.stopConnecting.set(); });
        });
        REQUIRE(results.at("a").error() == EtcdError::QUITTING);
    }
}
