#include "Common.h"
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/coroutines/AsyncGenerator.h>
#include <ichor/coroutines/AsyncManualResetEvent.h>
#include <optional>

namespace {
#ifdef ICHOR_HAVE_STD_STACKTRACE
    AsyncGenerator<int> countingGenerator() {
        int i{};
        while(true) {
            co_yield i++;
        }
    }

    AsyncGenerator<int> returningGenerator() {
        co_return 5;
    }

    AsyncGenerator<int> waitingGenerator(AsyncManualResetEvent &evt) {
        co_await evt;
        co_yield 42;
        co_return 0;
    }

    // Suspends the generator at its first co_yield, which records a stack trace when enabled
    bool recordsStackTraceOnCoYield() {
        auto gen = countingGenerator();
        auto it = gen.begin();
        REQUIRE(*it.await_resume() == 0);
        return !gen.get_stacktrace().empty();
    }
#endif

    void startManagerThread(PriorityQueue &queue, DependencyManager &dm, std::thread &t) {
        t = std::thread([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            queue.start(CaptureSigInt);
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);
        runForOrQueueEmpty(dm);
    }

    template <typename F>
    void runOnManagerThread(PriorityQueue &queue, DependencyManager &dm, F &&f) {
        std::thread t;
        startManagerThread(queue, dm, t);

        queue.pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            f();
            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();
    }
}

TEST_CASE("CoroutineStackTraceTests: off by default") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    REQUIRE_FALSE(dm.coroutineStackTracesEnabled());

    bool ran{};
    runOnManagerThread(*queue, dm, [&]() {
        REQUIRE_FALSE(dm.coroutineStackTracesEnabled());
#ifdef ICHOR_HAVE_STD_STACKTRACE
        REQUIRE_FALSE(recordsStackTraceOnCoYield());
#endif
        ran = true;
    });
    REQUIRE(ran);
}

TEST_CASE("CoroutineStackTraceTests: enabled before start applies to the manager's thread, can be changed while running") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    // set on another thread than the one the manager will run on
    dm.setCoroutineStackTracesEnabled(true);
    REQUIRE(dm.coroutineStackTracesEnabled());
    Ichor::v1::Detail::_captureCoroutineStackTraces = false;

    bool ran{};
    runOnManagerThread(*queue, dm, [&]() {
        REQUIRE(dm.coroutineStackTracesEnabled());
#ifdef ICHOR_HAVE_STD_STACKTRACE
        REQUIRE(recordsStackTraceOnCoYield());
#endif

        dm.setCoroutineStackTracesEnabled(false);
        REQUIRE_FALSE(dm.coroutineStackTracesEnabled());
#ifdef ICHOR_HAVE_STD_STACKTRACE
        REQUIRE_FALSE(recordsStackTraceOnCoYield());
#endif

        dm.setCoroutineStackTracesEnabled(true);
#ifdef ICHOR_HAVE_STD_STACKTRACE
        REQUIRE(recordsStackTraceOnCoYield());
#endif
        ran = true;
    });
    REQUIRE(ran);
}

TEST_CASE("CoroutineStackTraceTests: a manager that stopped doesn't leave capturing on for its thread") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    dm.setCoroutineStackTracesEnabled(true);
    Ichor::v1::Detail::_captureCoroutineStackTraces = false;

    bool capturingAfterStop{true};
    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        queue->start(CaptureSigInt);
        capturingAfterStop = Ichor::v1::Detail::_captureCoroutineStackTraces;
    });
    Ichor::v1::Detail::_local_dm = nullptr;
    t.join();

    REQUIRE_FALSE(capturingAfterStop);
}

#ifdef ICHOR_HAVE_STD_STACKTRACE
TEST_CASE("CoroutineStackTraceTests: recorded when a co_await on a generator has to wait") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    dm.setCoroutineStackTracesEnabled(true);
    Ichor::v1::Detail::_captureCoroutineStackTraces = false;

    AsyncManualResetEvent evt;
    std::optional<AsyncGenerator<int>> gen;
    bool emptyBeforeAwait{};
    bool recordedWhileAwaiting{};
    int value{};

    std::thread t;
    startManagerThread(*queue, dm, t);

    queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
        gen.emplace(waitingGenerator(evt));
        emptyBeforeAwait = gen->get_stacktrace().empty();
        // the generator waits for evt before it yields, so this co_await suspends
        auto it = co_await gen->begin();
        value = *it;
        co_return {};
    });
    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        recordedWhileAwaiting = !gen->get_stacktrace().empty();
        evt.set();
    });
    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        gen.reset();
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });
    t.join();

    REQUIRE(emptyBeforeAwait);
    REQUIRE(recordedWhileAwaiting);
    REQUIRE(value == 42);
}

TEST_CASE("CoroutineStackTraceTests: recorded on co_yield") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    dm.setCoroutineStackTracesEnabled(true);
    Ichor::v1::Detail::_captureCoroutineStackTraces = false;

    bool recorded{};
    runOnManagerThread(*queue, dm, [&]() {
        recorded = recordsStackTraceOnCoYield();
    });
    REQUIRE(recorded);
}

TEST_CASE("CoroutineStackTraceTests: not recorded for a generator that never calls co_await or co_yield") {
    // A finished generator suspends once more in final_suspend (co_return), which goes through the same operation as co_yield.
    // Only co_await and co_yield should record a stack trace.
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    dm.setCoroutineStackTracesEnabled(true);
    Ichor::v1::Detail::_captureCoroutineStackTraces = false;

    std::thread t;
    startManagerThread(*queue, dm, t);

    // consumed directly
    bool directEmpty{};
    int directValue{};
    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        auto gen = returningGenerator();
        auto it = gen.begin();
        directValue = *it.await_resume();
        directEmpty = gen.get_stacktrace().empty();
    });
    runForOrQueueEmpty(dm);

    // consumed by another coroutine, the way Ichor's own coroutines use generators. The generator finishes right away, so the
    // co_await doesn't have to wait.
    bool awaitedEmpty{};
    int awaitedValue{};
    queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
        auto gen = returningGenerator();
        auto it = co_await gen.begin();
        awaitedValue = *it;
        awaitedEmpty = gen.get_stacktrace().empty();
        co_return {};
    });
    runForOrQueueEmpty(dm);

    queue->pushEvent<QuitEvent>(ServiceIdType{0});
    t.join();

    REQUIRE(directValue == 5);
    REQUIRE(directEmpty);
    REQUIRE(awaitedValue == 5);
    REQUIRE(awaitedEmpty);
}
#endif
