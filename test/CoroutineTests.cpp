#include "Common.h"
#include "TestServices/GeneratorService.h"
#include "TestServices/AwaitService.h"
#include "TestServices/MultipleAwaitersService.h"
#include "TestServices/AsyncUsingTimerService.h"
#include "TestServices/AwaitReturnService.h"
#include "TestServices/StopsInAsyncStartService.h"
#include "TestServices/DependencyOfflineWhileStartingService.h"
#include "TestServices/DependencyOnlineWhileStoppingService.h"
#include "TestServices/CoroutineBookkeepingServices.h"
#include <ichor/events/RunFunctionEvent.h>
#include "../examples/common/DebugService.h"
#include <memory>

std::unique_ptr<Ichor::AsyncManualResetEvent> testEvt;
std::unique_ptr<Ichor::AsyncAutoResetEvent> testAutoEvt;
uint64_t AwaitNoCopy::countConstructed{};
uint64_t AwaitNoCopy::countDestructed{};
uint64_t AwaitNoCopy::countMoved{};

#if defined(TEST_URING)
#include <ichor/event_queues/IOUringQueue.h>
#include <ichor/services/timer/IOUringTimerFactoryFactory.h>
#include <ichor/stl/LinuxUtils.h>
#include <catch2/generators/catch_generators.hpp>

#define QIMPL IOUringQueue
#define TFFIMPL IOUringTimerFactoryFactory
#elif defined(TEST_SDEVENT)
#include <ichor/event_queues/SdeventQueue.h>
#include <ichor/services/timer/TimerFactoryFactory.h>

#define QIMPL SdeventQueue
#define TFFIMPL TimerFactoryFactory
#else
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/services/timer/TimerFactoryFactory.h>
#define TFFIMPL TimerFactoryFactory
#define QIMPL PriorityQueue
#endif

#if defined(TEST_URING)
tl::optional<v1::Version> emulateKernelVersion;

TEST_CASE("CoroutineTests_uring") {

    auto version = Ichor::v1::kernelVersion();

    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        return;
    }

    auto gen_i = GENERATE(1, 2);

    if(gen_i == 2) {
        emulateKernelVersion = v1::Version{.major=5, .minor=18, .patch=0};
        fmt::println("emulating kernel version {}", *emulateKernelVersion);
    } else {
        fmt::println("kernel version {}", *version);
    }

#elif defined(TEST_SDEVENT)
TEST_CASE("CoroutineTests_sdevent") {
#else
TEST_CASE("CoroutineTests") {
#endif

    testEvt = std::make_unique<Ichor::AsyncManualResetEvent>();

    SECTION("Required dependencies") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<GeneratorService, IGeneratorService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour>{
            auto services = dm.getStartedServices<IGeneratorService>();

            REQUIRE(services.size() == 1);

            auto gen = services[0]->infinite_int();
            INTERNAL_DEBUG("infinite_int");
            auto it = gen.begin();
            INTERNAL_DEBUG("it");
            REQUIRE(*it.await_resume() == 0);
            INTERNAL_DEBUG("resume");
            it = gen.begin();
            INTERNAL_DEBUG("it2");
            REQUIRE(*it.await_resume() == 1);
            INTERNAL_DEBUG("resume2");
            it = gen.begin();
            INTERNAL_DEBUG("it3");
            REQUIRE(*it.await_resume() == 2);
            INTERNAL_DEBUG("resume3");

            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
            INTERNAL_DEBUG("quit");

            co_return {};
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("co_await in function") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<AwaitService, IAwaitService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
            auto services = dm.getStartedServices<IAwaitService>();

            REQUIRE(services.size() == 1);

            INTERNAL_DEBUG("before");

            co_await services[0]->await_something();

            INTERNAL_DEBUG("after");

            co_yield {};

            INTERNAL_DEBUG("quit");

            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});

            INTERNAL_DEBUG("after2");

            co_return {};
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, []() {
            INTERNAL_DEBUG("set");
            testEvt->set();
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("co_await in event handler") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<EventAwaitService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<AwaitEvent>(ServiceIdType{0});

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, []() {
            INTERNAL_DEBUG("set");
            testEvt->set();
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("multiple awaiters in event handler") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        testAutoEvt = std::make_unique<Ichor::AsyncAutoResetEvent>();
        ServiceIdType svcId{};

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            svcId = dm.createServiceManager<MultipleAwaitService, IMultipleAwaitService>()->getServiceId();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            INTERNAL_DEBUG("set");
            auto svc = dm.getService<IMultipleAwaitService>(svcId);
            REQUIRE(svc);
            testAutoEvt->set_all();
            REQUIRE((*svc).first->getCount() == 2);
            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("co_await in timer service") {
        fmt::print("co_await in timer service\n");
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType dbgSvcId{};

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<AwaitService, IAwaitService>();
            dm.createServiceManager<AsyncUsingTimerService>();
            dbgSvcId = dm.createServiceManager<DebugService, IDebugService>()->getServiceId();
            dm.createServiceManager<TFFIMPL>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, []() {
            INTERNAL_DEBUG("set");
            testEvt->set();
        });


        auto start = std::chrono::steady_clock::now();
        while(queue->is_running()) {
            std::this_thread::sleep_for(10ms);
            auto now = std::chrono::steady_clock::now();
            if(now - start >= 10s) {
                break;
            }
        }

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto dbgSvc = dm.getService<IDebugService>(dbgSvcId);
            REQUIRE(dbgSvc);
            dbgSvc->first->printServices();
        });

        start = std::chrono::steady_clock::now();
        while(queue->is_running()) {
            std::this_thread::sleep_for(10ms);
            auto now = std::chrono::steady_clock::now();
            if(now - start >= 10s) {
                break;
            }
        }

        auto now = std::chrono::steady_clock::now();
        REQUIRE(now - start < 10s);

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("co_await user defined struct generator") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType svcId{};
        AwaitNoCopy::countConstructed = 0;
        AwaitNoCopy::countDestructed = 0;
        AwaitNoCopy::countMoved = 0;

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            svcId = dm.createServiceManager<AwaitReturnService, IAwaitReturnService>()->getServiceId();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
            auto svc = dm.getService<IAwaitReturnService>(svcId);
            REQUIRE(svc);
            auto &await = *co_await (*svc).first->Await().begin();
            co_return {};
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm]() {
            INTERNAL_DEBUG("set");
            testEvt->set();
            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE(AwaitNoCopy::countConstructed == 1);
        REQUIRE(AwaitNoCopy::countDestructed == 2);
        REQUIRE(AwaitNoCopy::countMoved == 1);

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("co_await user defined struct task") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType svcId{};
        AwaitNoCopy::countConstructed = 0;
        AwaitNoCopy::countDestructed = 0;
        AwaitNoCopy::countMoved = 0;

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            svcId = dm.createServiceManager<AwaitReturnService, IAwaitReturnService>()->getServiceId();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
            auto svc = dm.getService<IAwaitReturnService>(svcId);
            REQUIRE(svc);
            auto await = co_await (*svc).first->AwaitTask();
            REQUIRE(await.countConstructed == 1);
            co_return {};
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm]() {
            INTERNAL_DEBUG("set");
            testEvt->set();
            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE(AwaitNoCopy::countConstructed == 1);
        REQUIRE(AwaitNoCopy::countDestructed == 3);
        REQUIRE(AwaitNoCopy::countMoved == 2);

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("stop in async start") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<StopsInAsyncStartService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("Dependency offline while starting service") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType svcId{};

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            svcId = dm.createServiceManager<DependencyOfflineWhileStartingService, IDependencyOfflineWhileStartingService>()->getServiceId();
            dm.createServiceManager<UselessService, IUselessService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm, svcId]() {
            auto services = dm.getStartedServices<IDependencyOfflineWhileStartingService>();

            REQUIRE(services.empty());

            auto svcs = dm.getAllServices();

#if defined(TEST_URING) || defined(TEST_SDEVENT)
            REQUIRE(svcs.size() == 5);
#else
            REQUIRE(svcs.size() == 4);
#endif

            REQUIRE(svcs.find(svcId)->second->getServiceState() == Ichor::ServiceState::STARTING);

            testEvt->set();

            REQUIRE(svcs.find(svcId)->second->getServiceState() == Ichor::ServiceState::INJECTING);
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm, svcId]() {
            auto svcs = dm.getAllServices();

            REQUIRE(svcs.find(svcId)->second->getServiceState() == Ichor::ServiceState::INSTALLED);

            auto services = dm.getStartedServices<IDependencyOfflineWhileStartingService>();

            REQUIRE(services.empty());

            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("Dependency online while stopping service") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType svcId{};

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            svcId = dm.createServiceManager<DependencyOnlineWhileStoppingService, IDependencyOnlineWhileStoppingService>()->getServiceId();
            dm.createServiceManager<UselessService, IUselessService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm, svcId]() {
            auto services = dm.getStartedServices<IDependencyOnlineWhileStoppingService>();

            REQUIRE(services.empty());

            auto svcs = dm.getAllServices();

#if defined(TEST_URING) || defined(TEST_SDEVENT)
            REQUIRE(svcs.size() == 5);
#else
            REQUIRE(svcs.size() == 4);
#endif

            REQUIRE(svcs.find(svcId)->second->getServiceState() == Ichor::ServiceState::STOPPING);

            testEvt->set();

            REQUIRE(svcs.find(svcId)->second->getServiceState() == Ichor::ServiceState::INSTALLED);
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm, svcId]() {
            auto services = dm.getStartedServices<IDependencyOnlineWhileStoppingService>();

            // Its dependency was asked to start again while it was stopping: that happens once it has stopped, after which this one starts too
            REQUIRE(services.size() == 1);

            auto svcs = dm.getAllServices();

#if defined(TEST_URING) || defined(TEST_SDEVENT)
            REQUIRE(svcs.size() == 5);
#else
            REQUIRE(svcs.size() == 4);
#endif
            REQUIRE(svcs.find(svcId)->second->getServiceState() == Ichor::ServiceState::ACTIVE);

            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("Quitting stops a service with suspended coroutines once, not once per coroutine") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        constexpr uint64_t WORKERS = 3;
        uint64_t stops{};
        auto stopInterceptor = dm.registerGlobalEventInterceptor<StopServiceEvent>([&](StopServiceEvent const &) -> bool {
            stops++;
            return AllowOthersHandling;
        }, [](StopServiceEvent const &, bool) {});
        // While quitting
        tl::optional<uint64_t> reconciles{};
        auto quitInterceptor = dm.registerGlobalEventInterceptor<QuitEvent>([&](QuitEvent const &) -> bool {
            reconciles = 0;
            return AllowOthersHandling;
        }, [](QuitEvent const &, bool) {});
        auto reconcileInterceptor = dm.registerGlobalEventInterceptor<ReconcileEvent>([&](ReconcileEvent const &) -> bool {
            if(reconciles) {
                (*reconciles)++;
            }
            return AllowOthersHandling;
        }, [](ReconcileEvent const &, bool) {});

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<UselessService, IUselessService>();
            for(uint64_t i = 0; i < WORKERS; i++) {
                dm.createServiceManager<CoroutinesAtQuitService>();
            }
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm]() {
            REQUIRE(dm.getStartedServices<IUselessService>().size() == 1);
            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
            // After the stops that the QuitEvent causes, which find the coroutines still waiting
            dm.getEventQueue().pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, DEFAULT_DEADLINE + std::chrono::milliseconds(10), []() {
                testEvt->set();
            });
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
        // One for everything that quitting stops, at most one for each worker whose last coroutine is done, and one for the service they used.
        // Not one for each of the COROUTINES coroutines of each worker.
        REQUIRE(stops == 0);
        REQUIRE(reconciles.has_value());
        REQUIRE(*reconciles >= 1);
        REQUIRE(*reconciles <= 1 + WORKERS + 1);
    }

    SECTION("Coalesced async pushes from coroutines resumed by the completion of the previous one") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType svcId{};

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            svcId = dm.createServiceManager<CoalescingAsyncService, ICoalescingAsyncService>()->getServiceId();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm, svcId]() {
            auto svc = dm.getService<ICoalescingAsyncService>(svcId);
            REQUIRE(svc);
            // Both coroutines share one event per round. The push of the next round used to join the event that had just completed, which
            // never resumed it.
            REQUIRE((*svc).first->getFunctionsRun() == ICoalescingAsyncService::ROUNDS);
            REQUIRE((*svc).first->getFinishedCoroutines() == 2);
            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("Removing services doesn't look through the coroutines of other services") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        constexpr uint64_t PARKED = 10;
        constexpr uint64_t REMOVED = 5;
        std::vector<ServiceIdType> removedIds{};

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<ParkingEventHandlerService>();
            for(uint64_t i = 0; i < REMOVED; i++) {
                removedIds.push_back(dm.createServiceManager<UselessService, IUselessService>()->getServiceId());
            }
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm]() {
            for(uint64_t i = 0; i < PARKED; i++) {
                dm.getEventQueue().pushEvent<TypeCountingEvent>(ServiceIdType{0});
            }
        });

        runForOrQueueEmpty(dm);

        uint64_t getTypeCallsBefore{};
        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm, &removedIds, &getTypeCallsBefore]() {
            getTypeCallsBefore = TypeCountingEvent::getTypeCalls;
            for(auto id : removedIds) {
                dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, id, true);
            }
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm, &removedIds, &getTypeCallsBefore]() {
            auto const svcs = dm.getAllServices();
            for(auto id : removedIds) {
                REQUIRE(svcs.find(id) == svcs.end());
            }
            // Hardening checks that no coroutine is about a removed service. It used to do that by looking at the event of every parked
            // coroutine, so here REMOVED * PARKED times.
            REQUIRE(TypeCountingEvent::getTypeCalls == getTypeCallsBefore);

            testEvt->set();
            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("A coalesced push joins the event that is still waiting when another one of its service and type is done") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType svcId{};

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            svcId = dm.createServiceManager<CoalescingAfterOtherEventService, ICoalescingAfterOtherEventService>()->getServiceId();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm, svcId]() {
            auto svc = dm.getService<ICoalescingAfterOtherEventService>(svcId);
            REQUIRE(svc);
            REQUIRE((*svc).first->getFinishedCoroutines() == 2);
            REQUIRE((*svc).first->getFunctionsRun() == 2);
            REQUIRE_FALSE((*svc).first->getCoalescedFunctionRan());
            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("The coroutine counts of a removed service whose stop() was suspended are cleaned up") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        constexpr uint64_t REMOVED = 5;
        std::vector<ServiceIdType> removedIds{};

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            for(uint64_t i = 0; i < REMOVED; i++) {
                removedIds.push_back(dm.createServiceManager<AwaitingStopService>()->getServiceId());
            }
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        uint64_t countsBefore{};
        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm, &removedIds, &countsBefore]() {
            countsBefore = dm.getCoroutineCountsSize();
            for(auto id : removedIds) {
                dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, id, true);
            }
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm, &removedIds, &countsBefore]() {
            auto const svcs = dm.getAllServices();
            for(auto id : removedIds) {
                REQUIRE(svcs.find(id) == svcs.end());
            }
            // The stop() coroutine of each service was still parked when it was removed, its counts used to stay behind
            REQUIRE(dm.getCoroutineCountsSize() <= countsBefore);
            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("Coalesced pushes only join events of the same service and type") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        constexpr uint64_t SERVICES = 3;
        std::vector<ServiceIdType> svcIds{};
        uint64_t otherEventsHandled{};
        auto otherInterceptor = dm.registerGlobalEventInterceptor<OtherAwaitedEvent>([&](OtherAwaitedEvent const &) -> bool {
            otherEventsHandled++;
            return AllowOthersHandling;
        }, [](OtherAwaitedEvent const &, bool) {});

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            for(uint64_t i = 0; i < SERVICES; i++) {
                svcIds.push_back(dm.createServiceManager<CoalescingPerServiceAndTypeService, ICoalescingPerServiceAndTypeService>()->getServiceId());
            }
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm, &svcIds, &otherEventsHandled]() {
            for(auto id : svcIds) {
                auto svc = dm.getService<ICoalescingPerServiceAndTypeService>(id);
                REQUIRE(svc);
                // Its own RunFunctionEvent, not that of another service
                REQUIRE((*svc).first->getFunctionsRun() == 1);
                REQUIRE((*svc).first->getFinishedCoroutines() == 2);
            }
            // An OtherAwaitedEvent per service, not joined with the RunFunctionEvent of the same service
            REQUIRE(otherEventsHandled == SERVICES);
            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("Waiting for a service to start and to stop") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType svcId{};
        bool startWaiterResumed{};
        bool stopWaiterResumed{};

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            // Not started yet, it has no IUselessService
            svcId = dm.createServiceManager<RequiresUselessService, IRequiresUselessService>()->getServiceId();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm, &svcId, &startWaiterResumed, &stopWaiterResumed]() {
            auto &q = dm.getEventQueue();
            // Two wait for it to start, after which the second waits for it to stop
            q.pushEventWithDeadline<RunFunctionEventAsync>(ServiceIdType{0}, DEFAULT_DEADLINE, [svcId, &startWaiterResumed]() -> AsyncGenerator<IchorBehaviour> {
                tl::expected<void, WaitError> const started = co_await GetThreadLocalManager().waitForServiceStarted(svcId);
                REQUIRE(started);
                startWaiterResumed = true;
                co_return {};
            });
            q.pushEventWithDeadline<RunFunctionEventAsync>(ServiceIdType{0}, DEFAULT_DEADLINE + std::chrono::milliseconds(10), [svcId, &stopWaiterResumed]() -> AsyncGenerator<IchorBehaviour> {
                tl::expected<void, WaitError> const startedToo = co_await GetThreadLocalManager().waitForServiceStarted(svcId);
                REQUIRE(startedToo);
                tl::expected<void, WaitError> const stopped = co_await GetThreadLocalManager().waitForServiceStopped(svcId);
                REQUIRE(stopped);
                stopWaiterResumed = true;
                co_return {};
            });
            q.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, DEFAULT_DEADLINE + std::chrono::milliseconds(20), [&dm]() {
                dm.createServiceManager<UselessService, IUselessService>();
            });
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm, &svcId, &startWaiterResumed, &stopWaiterResumed]() {
            REQUIRE(dm.getStartedServices<IRequiresUselessService>().size() == 1);
            REQUIRE(startWaiterResumed);
            REQUIRE_FALSE(stopWaiterResumed);
            dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, svcId);
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm, &stopWaiterResumed]() {
            REQUIRE(stopWaiterResumed);
            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("A service stopped because its dependency stopped needs no StopServiceEvents of its own") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType dependentId{};
        ServiceIdType dependencyId{};
        uint64_t dependentStops{};
        auto stopInterceptor = dm.registerGlobalEventInterceptor<StopServiceEvent>([&](StopServiceEvent const &evt) -> bool {
            if(evt.serviceId == dependentId) {
                dependentStops++;
            }
            return AllowOthersHandling;
        }, [](StopServiceEvent const &, bool) {});

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dependencyId = dm.createServiceManager<UselessService, IUselessService>()->getServiceId();
            dependentId = dm.createServiceManager<RequiresUselessService, IRequiresUselessService>()->getServiceId();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });
        Ichor::v1::Detail::_local_dm = nullptr;

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm, &dependencyId]() {
            REQUIRE(dm.getStartedServices<IRequiresUselessService>().size() == 1);
            dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, dependencyId);
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm = dm, &dependentStops]() {
            REQUIRE(dm.getStartedServices<IRequiresUselessService>().empty());
            REQUIRE(dependentStops == 0);
            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    testEvt.reset();
}
