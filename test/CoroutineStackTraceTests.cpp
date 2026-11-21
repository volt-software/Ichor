#include "Common.h"
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/coroutines/AsyncGenerator.h>

namespace {
#ifdef ICHOR_HAVE_STD_STACKTRACE
    AsyncGenerator<int> countingGenerator() {
        int i{};
        while(true) {
            co_yield i++;
        }
    }

    // Suspends the generator at its first co_yield, which is where a stack trace is recorded when enabled
    bool recordsStackTrace() {
        auto gen = countingGenerator();
        auto it = gen.begin();
        REQUIRE(*it.await_resume() == 0);
        return !gen.get_stacktrace().empty();
    }
#endif

    template <typename F>
    void runOnManagerThread(PriorityQueue &queue, DependencyManager &dm, F &&f) {
        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            queue.start(CaptureSigInt);
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);
        runForOrQueueEmpty(dm);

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
        REQUIRE_FALSE(recordsStackTrace());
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
        REQUIRE(recordsStackTrace());
#endif

        dm.setCoroutineStackTracesEnabled(false);
        REQUIRE_FALSE(dm.coroutineStackTracesEnabled());
#ifdef ICHOR_HAVE_STD_STACKTRACE
        REQUIRE_FALSE(recordsStackTrace());
#endif

        dm.setCoroutineStackTracesEnabled(true);
#ifdef ICHOR_HAVE_STD_STACKTRACE
        REQUIRE(recordsStackTrace());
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
