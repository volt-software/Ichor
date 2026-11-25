#pragma once

// ServicesTests is split over ServicesTests.cpp and the files in this directory, which are compiled in parallel: as one file it took the
// longest of all files to compile, by far. They are linked into one executable per queue (test/CMakeLists.txt): ServicesTests and
// ServicesTests_ordered (TEST_ORDERED) with the PriorityQueue, ServicesTests_uring (TEST_URING) and ServicesTests_sdevent (TEST_SDEVENT).
// Each file has one test case, starting with SERVICES_TESTS_SETUP().

#include "../Common.h"
#include <ichor/coroutines/AsyncManualResetEvent.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/services/logging/CoutFrameworkLogger.h>

#if defined(SPLIT_TEST_SHARED)
// The files in Shared/ are compiled once for every variant, so they don't know the queue: QIMPL, TFFIMPL and SERVICES_TESTS_NAME stay
// undefined, and code that depends on the variant doesn't compile there.
#elif defined(TEST_URING)
#include <ichor/event_queues/IOUringQueue.h>
#include <ichor/services/timer/IOUringTimerFactoryFactory.h>
#include <ichor/services/timer/IOUringTimer.h>
#include <ichor/stl/LinuxUtils.h>
#include <catch2/generators/catch_generators.hpp>

#define QIMPL IOUringQueue
#define TFFIMPL IOUringTimerFactoryFactory
#define SERVICES_TESTS_NAME "ServicesTests_uring"
#elif defined(TEST_SDEVENT)
#include <ichor/event_queues/SdeventQueue.h>
#include <ichor/services/timer/TimerFactoryFactory.h>
#include <ichor/services/timer/Timer.h>

#define QIMPL SdeventQueue
#define TFFIMPL TimerFactoryFactory
#define SERVICES_TESTS_NAME "ServicesTests_sdevent"
#else
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/services/timer/TimerFactoryFactory.h>
#include <ichor/services/timer/Timer.h>
#define TFFIMPL TimerFactoryFactory
#ifdef TEST_ORDERED
#define QIMPL OrderedPriorityQueue
#define SERVICES_TESTS_NAME "ServicesTests_ordered"
#else
#define QIMPL PriorityQueue
#define SERVICES_TESTS_NAME "ServicesTests"
#endif
#endif

// Defined in ServicesTests.cpp
extern std::atomic<uint64_t> evtGate;
extern std::unique_ptr<Ichor::AsyncManualResetEvent> testEvt;

#if defined(TEST_URING)
// The kernel version the IOUringQueue should act as if it runs on, to test what it does on older kernels
extern tl::optional<v1::Version> emulateKernelVersion;

// Skips the test case on kernels older than 5.18, and runs it twice: with what the kernel supports, and as if it were 5.18
#define SERVICES_TESTS_SETUP()                                                                  \
    auto const servicesTestsKernelVersion = Ichor::v1::kernelVersion();                         \
    REQUIRE(servicesTestsKernelVersion);                                                        \
    if(servicesTestsKernelVersion < v1::Version{.major = 5, .minor = 18, .patch = 0}) {         \
        return;                                                                                 \
    }                                                                                           \
    if(GENERATE(1, 2) == 2) {                                                                   \
        emulateKernelVersion = v1::Version{.major = 5, .minor = 18, .patch = 0};                \
        fmt::println("emulating kernel version {}", *emulateKernelVersion);                     \
    } else {                                                                                    \
        emulateKernelVersion = tl::nullopt;                                                     \
        fmt::println("kernel version {}", *servicesTestsKernelVersion);                         \
    }                                                                                           \
    testEvt.reset();                                                                            \
    evtGate.store(0, std::memory_order_release)
#else
#define SERVICES_TESTS_SETUP()                                                                  \
    testEvt.reset();                                                                            \
    evtGate.store(0, std::memory_order_release)
#endif

inline void DisplayServices(DependencyManager &dm) {
    auto svcs = dm.getAllServices();
    for(auto &[k, v] : svcs) {
        fmt::println("svc: {}:{} state {}", k, v->getServiceName(), v->getServiceState());
        for(auto &[pk, pv] : v->getProperties()) {
            fmt::println("\tprop: {} {}", pk, pv);
        }
    }
}

/// Runs fn on the thread of the dm and waits for it to finish
template <typename Queue, typename Fn>
void runOnDm(Queue &queue, Fn &&fn) {
    std::atomic<bool> done{};
    queue.template pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        fn();
        done.store(true, std::memory_order_release);
    });
    auto const start = std::chrono::steady_clock::now();
    while(!done.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(500us);
        REQUIRE(std::chrono::steady_clock::now() - start < 10s);
    }
}

/// Waits until pred, evaluated on the thread of the dm, returns true
template <typename Queue, typename Pred>
void waitOnDm(Queue &queue, Pred &&pred) {
    auto const start = std::chrono::steady_clock::now();
    while(true) {
        bool satisfied{};
        runOnDm(queue, [&]() {
            satisfied = pred();
        });
        if(satisfied) {
            return;
        }
        std::this_thread::sleep_for(1ms);
        REQUIRE(std::chrono::steady_clock::now() - start < 10s);
    }
}
