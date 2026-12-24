// How Ichor gets services from what they are to what they should be, see Lifecycle.h
#include "Common.h"
#include <ichor/event_queues/CondVarQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/coroutines/AsyncManualResetEvent.h>

using namespace Ichor;
using namespace Ichor::v1;
using Ichor::v1::Detail::DesiredState;
using Ichor::v1::Detail::LifecycleAction;
using Ichor::v1::Detail::LifecycleInputs;
using Ichor::v1::Detail::nextLifecycleAction;

namespace {
    struct IFirst {
    protected:
        ~IFirst() = default;
    };
    struct ISecond {
    protected:
        ~ISecond() = default;
    };
    struct IThird {
    protected:
        ~IThird() = default;
    };

    /// What happened, in order
    using Log = std::vector<std::string>;

    struct ScriptConfig final {
        std::string name;
        Log *log{};
        std::vector<std::function<void(DependencyRegister &, class Scripted &)>> requests{};
        /// start()/stop() wait for these
        AsyncManualResetEvent *startWaitsFor{};
        AsyncManualResetEvent *stopWaitsFor{};
        /// How many times start() fails before it succeeds
        uint32_t failures{};
        /// Set when the service has to stop
        AsyncManualResetEvent *setOnStopRequest{};
    };

    /// Implements and requests whatever a test needs
    class Scripted final : public IFirst, public ISecond, public IThird, public AdvancedService<Scripted> {
    public:
        using Config = ScriptConfig;

        Scripted(DependencyRegister &reg, Properties props, Config config) : AdvancedService(std::move(props)), _config(std::move(config)) {
            for(auto &request : _config.requests) {
                request(reg, *this);
            }
        }
        ~Scripted() final = default;

    private:
        Task<tl::expected<void, StartError>> start() final {
            if(_config.startWaitsFor != nullptr) {
                log("starting");
                co_await *_config.startWaitsFor;
            }
            if(_config.failures > 0) {
                _config.failures--;
                log("failed");
                co_return tl::unexpected(StartError::FAILED);
            }
            log("start");
            co_return {};
        }
        Task<void> stop() final {
            if(_config.stopWaitsFor != nullptr) {
                log("stopping");
                co_await *_config.stopWaitsFor;
            }
            log("stop");
            co_return;
        }
        void onStopRequested() final {
            if(_config.setOnStopRequest != nullptr) {
                log(isStopRequested() ? "stop requested" : "not stop requested");
                _config.setOnStopRequest->set();
            }
        }

        void log(std::string_view what) {
            if(_config.log != nullptr) {
                _config.log->push_back(fmt::format("{} {}", _config.name, what));
            }
        }

        void addDependencyInstance(Ichor::ScopedServiceProxy<IFirst*>, IService &isvc) {
            log(fmt::format("+1:{}", nameOf(isvc)));
        }
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IFirst*>, IService &isvc) {
            log(fmt::format("-1:{}", nameOf(isvc)));
        }
        void addDependencyInstance(Ichor::ScopedServiceProxy<ISecond*>, IService &isvc) {
            log(fmt::format("+2:{}", nameOf(isvc)));
        }
        void removeDependencyInstance(Ichor::ScopedServiceProxy<ISecond*>, IService &isvc) {
            log(fmt::format("-2:{}", nameOf(isvc)));
        }

        static std::string_view nameOf(IService &isvc) {
            return static_cast<Scripted &>(static_cast<AdvancedService<Scripted> &>(isvc))._config.name;
        }

        friend DependencyRegister;

        Config _config;
    };

    template <typename Interface>
    std::function<void(DependencyRegister &, Scripted &)> require(DependencyFlags flags = DependencyFlags::REQUIRED) {
        return [flags](DependencyRegister &reg, Scripted &svc) {
            reg.registerDependency<Interface>(&svc, flags);
        };
    }

    /// A DependencyManager on its own thread
    struct Fixture final {
        explicit Fixture(std::function<void(Fixture &)> create) {
            thread = std::thread([this, create = std::move(create)]() {
                Ichor::v1::Detail::_local_dm = &dm;
                dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
                create(*this);
                queue->start(CaptureSigInt);
            });
            settle();
        }

        /// Runs fn on the thread of the DependencyManager and everything that follows from it
        void run(std::function<void()> fn) {
            queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, std::move(fn));
            settle();
        }

        /// Like run() for a coroutine, which may still be waiting afterwards
        void runAsync(std::function<AsyncGenerator<IchorBehaviour>()> fn) {
            queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, std::move(fn));
            settle();
        }

        void settle() {
            runForOrQueueEmpty(dm);
        }

        void stop(ServiceIdType svcId, bool remove = false) {
            run([this, svcId, remove]() { dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, svcId, remove); });
        }
        void start(ServiceIdType svcId) {
            run([this, svcId]() { dm.getEventQueue().pushEvent<StartServiceEvent>(ServiceIdType{0}, svcId); });
        }

        /// Creates a service that logs, only from create() or run()
        template <typename... Interfaces>
        ServiceIdType add(ScriptConfig config) {
            config.log = &log;
            return dm.createServiceManager<Scripted, Interfaces...>(std::move(config))->getServiceId();
        }

        ServiceState stateOf(ServiceIdType svcId) {
            ServiceState state{};
            run([&]() {
                auto const svcs = dm.getAllServices();
                auto const svc = svcs.find(svcId);
                state = svc == svcs.end() ? ServiceState::UNINSTALLED : svc->second->getServiceState();
            });
            return state;
        }

        /// The log since the last call
        Log took() {
            Log ret;
            run([&]() { ret = std::exchange(log, {}); });
            return ret;
        }

        void quit() {
            queue->pushEvent<QuitEvent>(ServiceIdType{0});
            thread.join();
        }

        std::unique_ptr<CondVarQueue> queue{std::make_unique<CondVarQueue>()};
        DependencyManager &dm{queue->getManager()};
        Log log{};
        std::thread thread;
    };
}

TEST_CASE("LifecycleTests: what has to happen to a service") {
    using enum ServiceState;
    using enum DesiredState;

    // Straight from created to running, and back to removed
    STATIC_REQUIRE(nextLifecycleAction({.state = INSTALLED}) == LifecycleAction::START);
    STATIC_REQUIRE(nextLifecycleAction({.state = INJECTING}) == LifecycleAction::ACTIVATE);
    STATIC_REQUIRE(nextLifecycleAction({.state = ACTIVE}) == LifecycleAction::NONE);
    STATIC_REQUIRE(nextLifecycleAction({.state = ACTIVE, .desired = REMOVED}) == LifecycleAction::UNINJECT);
    STATIC_REQUIRE(nextLifecycleAction({.state = UNINJECTING, .desired = REMOVED}) == LifecycleAction::STOP);
    STATIC_REQUIRE(nextLifecycleAction({.state = INSTALLED, .desired = REMOVED}) == LifecycleAction::REMOVE);

    // Reasons not to start
    STATIC_REQUIRE(nextLifecycleAction({.state = INSTALLED, .satisfied = false}) == LifecycleAction::NONE);
    STATIC_REQUIRE(nextLifecycleAction({.state = INSTALLED, .startFailed = true}) == LifecycleAction::NONE);
    STATIC_REQUIRE(nextLifecycleAction({.state = INSTALLED, .quitting = true}) == LifecycleAction::NONE);
    STATIC_REQUIRE(nextLifecycleAction({.state = INSTALLED, .desired = STOPPED}) == LifecycleAction::NONE);

    // Having to stop right after starting: it is never injected into others
    STATIC_REQUIRE(nextLifecycleAction({.state = INJECTING, .desired = STOPPED}) == LifecycleAction::UNINJECT);
    STATIC_REQUIRE(nextLifecycleAction({.state = INJECTING, .losesRequiredProvider = true}) == LifecycleAction::UNINJECT);
    STATIC_REQUIRE(nextLifecycleAction({.state = INJECTING, .quitting = true}) == LifecycleAction::UNINJECT);

    // Stopping, whether it is wanted or not
    STATIC_REQUIRE(nextLifecycleAction({.state = ACTIVE, .desired = STOPPED}) == LifecycleAction::UNINJECT);
    STATIC_REQUIRE(nextLifecycleAction({.state = ACTIVE, .losesRequiredProvider = true}) == LifecycleAction::UNINJECT);
    // Quitting makes services REMOVED in the order of their deadlines, not by itself
    STATIC_REQUIRE(nextLifecycleAction({.state = ACTIVE, .quitting = true}) == LifecycleAction::NONE);
    // Once started, stopping can't be undone, it starts again afterwards
    STATIC_REQUIRE(nextLifecycleAction({.state = UNINJECTING}) == LifecycleAction::STOP);

    // Others use it
    STATIC_REQUIRE(nextLifecycleAction({.state = UNINJECTING, .desired = REMOVED, .inUse = true}) == LifecycleAction::NONE);
    STATIC_REQUIRE(nextLifecycleAction({.state = ACTIVE, .desired = REMOVED, .inUse = true}) == LifecycleAction::UNINJECT);

    // Nothing while start() or stop() is suspended
    for(auto const state : {INSTALLED, INJECTING, STARTING, ACTIVE, UNINJECTING, STOPPING}) {
        for(auto const desired : {RUNNING, STOPPED, REMOVED}) {
            REQUIRE(nextLifecycleAction({.state = state, .desired = desired, .busy = true}) == LifecycleAction::NONE);
        }
    }
}

TEST_CASE("LifecycleTests: services start after and stop before what they require") {
    ServiceIdType a{};
    Fixture f{[&](Fixture &x) {
        // The other way around than they can start
        x.add<IThird>({.name = "c", .requests = {require<ISecond>()}});
        x.add<ISecond>({.name = "b", .requests = {require<IFirst>()}});
        a = x.add<IFirst>({.name = "a"});
    }};
    REQUIRE(f.took() == Log{"a start", "b +1:a", "b start", "c +2:b", "c start"});

    f.stop(a);
    REQUIRE(f.took() == Log{"c stop", "c -2:b", "b stop", "b -1:a", "a stop"});
    REQUIRE(f.stateOf(a) == ServiceState::INSTALLED);

    f.start(a);
    REQUIRE(f.took() == Log{"a start", "b +1:a", "b start", "c +2:b", "c start"});

    // Removed services don't have to give back their providers first, nothing uses them anymore
    f.quit();
    REQUIRE(f.log == Log{"c stop", "b stop", "a stop"});
}

TEST_CASE("LifecycleTests: a service that is started while it is stopping starts again afterwards") {
    AsyncManualResetEvent stopMayFinish{};
    ServiceIdType a{};
    Fixture f{[&](Fixture &x) { a = x.add<>({.name = "a", .stopWaitsFor = &stopMayFinish}); }};

    f.stop(a);
    REQUIRE(f.stateOf(a) == ServiceState::STOPPING);
    f.start(a);
    REQUIRE(f.stateOf(a) == ServiceState::STOPPING);
    f.run([&]() { stopMayFinish.set(); });
    REQUIRE(f.stateOf(a) == ServiceState::ACTIVE);
    REQUIRE(f.took() == Log{"a start", "a stopping", "a stop", "a start"});

    // Removing it is final
    f.run([&]() { stopMayFinish.reset(); });
    f.stop(a, true);
    f.start(a);
    f.run([&]() { stopMayFinish.set(); });
    REQUIRE(f.stateOf(a) == ServiceState::UNINSTALLED);

    f.quit();
}

TEST_CASE("LifecycleTests: stopping with removal also removes a service that isn't running") {
    ServiceIdType neverStarted{};
    ServiceIdType stopped{};
    Fixture f{[&](Fixture &x) {
        neverStarted = x.add<>({.name = "never", .requests = {require<IFirst>()}});
        stopped = x.add<>({.name = "stopped"});
    }};

    f.stop(stopped);
    REQUIRE(f.stateOf(stopped) == ServiceState::INSTALLED);
    f.stop(stopped, true);
    f.stop(neverStarted, true);
    REQUIRE(f.stateOf(stopped) == ServiceState::UNINSTALLED);
    REQUIRE(f.stateOf(neverStarted) == ServiceState::UNINSTALLED);

    f.quit();
}

TEST_CASE("LifecycleTests: a service whose start() fails is tried again when asked, or when it gets a provider") {
    ServiceIdType a{};
    ServiceIdType provider{};
    Fixture f{[&](Fixture &x) {
        provider = x.add<IFirst>({.name = "p"});
        a = x.add<>({.name = "a", .requests = {require<IFirst>()}, .failures = 3});
    }};
    REQUIRE(f.took() == Log{"p start", "a +1:p", "a failed"});
    REQUIRE(f.stateOf(a) == ServiceState::INSTALLED);

    f.start(a);
    REQUIRE(f.took() == Log{"a failed"});

    f.stop(provider);
    REQUIRE(f.took() == Log{"a -1:p", "p stop"});
    f.start(provider);
    REQUIRE(f.took() == Log{"p start", "a +1:p", "a failed"});

    f.start(a);
    REQUIRE(f.took() == Log{"a start"});
    REQUIRE(f.stateOf(a) == ServiceState::ACTIVE);

    f.quit();
}

TEST_CASE("LifecycleTests: a required provider stops while start() is suspended") {
    AsyncManualResetEvent startMayFinish{};
    ServiceIdType a{};
    ServiceIdType provider{};
    ServiceIdType user{};
    Fixture f{[&](Fixture &x) {
        provider = x.add<IFirst>({.name = "p"});
        a = x.add<ISecond>({.name = "a", .requests = {require<IFirst>()}, .startWaitsFor = &startMayFinish});
        user = x.add<>({.name = "u", .requests = {require<ISecond>()}});
    }};
    REQUIRE(f.took() == Log{"p start", "a +1:p", "a starting"});

    f.stop(provider);
    REQUIRE(f.took().empty());
    REQUIRE(f.stateOf(provider) == ServiceState::UNINJECTING);

    // It is stopped right away: others never get to use it
    f.run([&]() { startMayFinish.set(); });
    REQUIRE(f.took() == Log{"a start", "a stop", "a -1:p", "p stop"});
    REQUIRE(f.stateOf(a) == ServiceState::INSTALLED);
    REQUIRE(f.stateOf(user) == ServiceState::INSTALLED);

    f.quit();
}

TEST_CASE("LifecycleTests: an optional provider stops while start() is suspended") {
    AsyncManualResetEvent startMayFinish{};
    ServiceIdType a{};
    ServiceIdType provider{};
    Fixture f{[&](Fixture &x) { provider = x.add<IFirst>({.name = "p"}); }};
    f.run([&]() { a = f.add<>({.name = "a", .requests = {require<IFirst>(DependencyFlags::NONE)}, .startWaitsFor = &startMayFinish}); });
    REQUIRE(f.took() == Log{"p start", "a +1:p", "a starting"});

    f.stop(provider);
    REQUIRE(f.took() == Log{"a -1:p", "p stop"});
    f.run([&]() { startMayFinish.set(); });
    REQUIRE(f.stateOf(a) == ServiceState::ACTIVE);

    f.quit();
}

TEST_CASE("LifecycleTests: a service can end what its start() or its coroutines wait for when it has to stop") {
    SECTION("start()") {
        // As in a service that keeps trying to connect
        AsyncManualResetEvent connected{};
        Fixture f{[&](Fixture &x) { x.add<>({.name = "a", .startWaitsFor = &connected, .setOnStopRequest = &connected}); }};
        REQUIRE(f.took() == Log{"a starting"});

        f.quit();
        REQUIRE(f.log == Log{"a stop requested", "a start", "a stop"});
    }

    SECTION("another coroutine") {
        AsyncManualResetEvent received{};
        ServiceIdType a{};
        Fixture f{[&](Fixture &x) { a = x.add<>({.name = "a", .setOnStopRequest = &received}); }};
        f.run([&]() {
            f.dm.getEventQueue().pushEvent<RunFunctionEventAsync>(a, [&]() -> AsyncGenerator<IchorBehaviour> {
                co_await received;
                f.log.emplace_back("a received");
                co_return {};
            });
        });
        REQUIRE(f.took() == Log{"a start"});

        f.stop(a);
        REQUIRE(f.took() == Log{"a stop requested", "a received", "a stop"});

        // Once per stop
        f.run([&]() { received.reset(); });
        f.start(a);
        f.stop(a);
        REQUIRE(f.took() == Log{"a start", "a stop requested", "a stop"});

        f.quit();
    }
}

namespace {
    /// Has a coroutine waiting for wait while its start() fails because it has to stop
    class FailsWhenStopped final : public AdvancedService<FailsWhenStopped> {
    public:
        struct Shared final {
            AsyncManualResetEvent wait{};
            bool waiting{};
            bool destroyedWhileWaiting{};
            bool destroyed{};
        };
        struct Config final {
            Shared *shared{};
        };

        FailsWhenStopped(DependencyRegister &, Properties props, Config config) : AdvancedService(std::move(props)), _shared(config.shared) {}
        ~FailsWhenStopped() final {
            _shared->destroyed = true;
            _shared->destroyedWhileWaiting = _shared->waiting;
        }

    private:
        Task<tl::expected<void, StartError>> start() final {
            GetThreadLocalEventQueue().pushEvent<RunFunctionEventAsync>(getServiceId(), [shared = _shared]() -> AsyncGenerator<IchorBehaviour> {
                shared->waiting = true;
                co_await shared->wait;
                shared->waiting = false;
                co_return {};
            });
            co_await _stopRequested;
            co_return tl::unexpected(StartError::FAILED);
        }
        void onStopRequested() final {
            _stopRequested.set();
        }

        Shared *_shared;
        AsyncManualResetEvent _stopRequested{};
    };
}

TEST_CASE("LifecycleTests: a service that fails to start while quitting is only removed after its coroutines finished") {
    auto queue = std::make_unique<CondVarQueue>();
    auto &dm = queue->getManager();
    FailsWhenStopped::Shared shared{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<FailsWhenStopped>(FailsWhenStopped::Config{&shared});
        queue->start(CaptureSigInt);
    });
    runForOrQueueEmpty(dm);

    bool waitedBefore{};
    bool destroyedBefore{};
    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() { waitedBefore = shared.waiting; });
    queue->pushEvent<QuitEvent>(ServiceIdType{0});
    // After everything that quitting can do without the coroutine
    queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, std::chrono::milliseconds(10000), [&]() {
        destroyedBefore = shared.destroyed;
        shared.wait.set();
    });
    t.join();

    REQUIRE(waitedBefore);
    REQUIRE(!destroyedBefore);
    queue.reset();
    REQUIRE(shared.destroyed);
    REQUIRE(!shared.destroyedWhileWaiting);
}

TEST_CASE("LifecycleTests: a provider of two interfaces only leaves the dependencies it filled") {
    ServiceIdType first{};
    ServiceIdType both{};
    ServiceIdType a{};
    Fixture f{[&](Fixture &x) { first = x.add<IFirst>({.name = "first"}); }};
    // Gets IFirst from one and ISecond from the other, which also provides IFirst
    f.run([&]() { a = f.add<>({.name = "a", .requests = {require<IFirst>(), require<ISecond>(DependencyFlags::NONE)}}); });
    f.run([&]() { both = f.add<IFirst, ISecond>({.name = "both"}); });
    REQUIRE(f.took() == Log{"first start", "a +1:first", "a start", "both start", "a +2:both"});

    f.stop(both);
    REQUIRE(f.took() == Log{"a -2:both", "both stop"});
    REQUIRE(f.stateOf(a) == ServiceState::ACTIVE);

    f.stop(first);
    REQUIRE(f.took() == Log{"a stop", "a -1:first", "first stop"});

    f.quit();
}

TEST_CASE("LifecycleTests: waiting for a service that won't start") {
    ServiceIdType fails{};
    ServiceIdType missing{};
    ServiceIdType removed{};
    Fixture f{[&](Fixture &x) {
        fails = x.add<>({.name = "fails", .requests = {require<IFirst>()}, .failures = 1});
        missing = x.add<>({.name = "missing", .requests = {require<ISecond>()}});
        removed = x.add<>({.name = "removed", .requests = {require<ISecond>()}});
    }};

    std::unordered_map<std::string, tl::expected<void, WaitError>> results{};
    auto const wait = [&](std::string name, ServiceIdType svcId) {
        f.runAsync([&, name = std::move(name), svcId]() -> AsyncGenerator<IchorBehaviour> {
            tl::expected<void, WaitError> const result = co_await f.dm.waitForServiceStarted(svcId);
            results.emplace(name, result);
            co_return {};
        });
    };
    wait("fails", fails);
    wait("missing", missing);
    wait("removed", removed);
    f.run([&]() { REQUIRE(results.empty()); });

    f.run([&]() { f.add<IFirst>({.name = "p"}); });
    f.stop(removed, true);
    f.run([&]() {
        REQUIRE(results.size() == 2);
        REQUIRE(results.at("fails").error() == WaitError::START_FAILED);
        REQUIRE(results.at("removed").error() == WaitError::SERVICE_REMOVED);
    });

    // Doesn't keep the program from quitting
    f.quit();
    REQUIRE(results.at("missing").error() == WaitError::QUITTING);
}

TEST_CASE("LifecycleTests: starting many services lets more urgent events in between") {
    uint64_t started{};
    uint64_t startedBefore{};
    struct Counting final : public AdvancedService<Counting> {
        Counting(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)), _started(getProperty<std::function<void()>>(getProperties(), "Started")) {
            reg.registerDependency<IFirst>(this, DependencyFlags::REQUIRED);
        }
        ~Counting() final = default;
        Task<tl::expected<void, StartError>> start() final {
            _started();
            co_return {};
        }
        void addDependencyInstance(Ichor::ScopedServiceProxy<IFirst*>, IService &) {}
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IFirst*>, IService &) {}
        std::function<void()> _started;
    };

    Fixture f{[&](Fixture &x) {
        for(uint32_t i = 0; i < 1'000; i++) {
            x.dm.createServiceManager<Counting>(Properties{{"Started", Ichor::v1::make_unformattable_any<std::function<void()>>([&]() {
                if(++started == 1) {
                    GetThreadLocalEventQueue().pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, INTERNAL_DEPENDENCY_DEADLINE - std::chrono::milliseconds(1), [&]() {
                        startedBefore = started;
                    });
                }
            })}});
        }
    }};
    // More work than settle() waits for. An event pushed before all of it is done can be due earlier than what is left.
    f.dm.runForOrQueueEmpty(10'000ms);
    f.run([&]() { f.add<IFirst>({.name = "p"}); });
    f.dm.runForOrQueueEmpty(10'000ms);
    f.run([&]() {
        REQUIRE(started == 1'000);
        REQUIRE(startedBefore > 0);
        REQUIRE(startedBefore <= 64);
    });

    f.quit();
}

TEST_CASE("LifecycleTests: services start with their own deadline, but never late") {
    Fixture f{[](Fixture &) {}};
    f.run([&]() {
        auto const add = [&](std::string name, RelativeDeadline deadline) {
            f.dm.createServiceManager<Scripted>(ScriptConfig{.name = std::move(name), .log = &f.log}, Properties{}, deadline);
        };
        f.queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 1s, [&]() { f.log.emplace_back("event"); });
        // Others can depend on it
        add("late", 1min);
        // Nothing can be before it, however long this takes
        add("urgent", -1min);
    });
    REQUIRE(f.took() == Log{"urgent start", "late start", "event"});
    f.quit();
}

TEST_CASE("LifecycleTests: quitting stops services in the order of their deadlines") {
    std::vector<RelativeDeadline> stopped{};
    struct Service final : public AdvancedService<Service> {
        struct Config final {
            std::vector<RelativeDeadline> *stopped{};
            RelativeDeadline deadline{};
            bool slow{};
        };
        Service(DependencyRegister &, Properties props, Config config) : AdvancedService(std::move(props)), _config(config) {}
        ~Service() final = default;
        Task<void> stop() final {
            if(_config.slow) {
                // Until long after the later deadlines, and lets the event loop handle other things in between
                std::this_thread::sleep_for(60ms);
                co_await GetThreadLocalManager().pushEventWithDeadlineAsync<RunFunctionEvent>(getServiceId(), 200ms, false, []() {});
            }
            _config.stopped->push_back(_config.deadline);
            co_return;
        }
        Config _config;
    };

    std::vector<RelativeDeadline> expected{};
    Fixture f{[&](Fixture &x) {
        auto const add = [&](RelativeDeadline deadline, bool slow = false) {
            x.dm.createServiceManager<Service>(Service::Config{.stopped = &stopped, .deadline = deadline, .slow = slow}, Properties{}, deadline);
            expected.push_back(deadline);
        };
        add(NO_DEADLINE);
        // Less apart than it takes to stop them
        for(int i = 0; i < 20; i++) {
            add(50ms + std::chrono::microseconds(i * 7 % 20));
        }
        add(20ms, true);
        // More than one ReconcileEvent handles
        for(int i = 0; i < 100; i++) {
            add(30ms);
        }
    }};
    f.quit();

    std::ranges::sort(expected);
    REQUIRE(stopped == expected);
}

TEST_CASE("LifecycleTests: services can be asked to quit more than once") {
    AsyncManualResetEvent evt{};
    Fixture f{[&](Fixture &x) {
        x.add({.name = "a", .stopWaitsFor = &evt});
        x.add({.name = "b"});
    }};
    f.queue->pushEvent<QuitEvent>(ServiceIdType{0});
    f.run([&]() { f.queue->pushEvent<QuitEvent>(ServiceIdType{0}); });
    f.run([&]() { evt.set(); });
    f.thread.join();
    REQUIRE(f.log == Log{"a start", "b start", "a stopping", "b stop", "a stop"});
}
