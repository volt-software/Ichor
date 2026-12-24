// Event handlers, loggers, event statistics and constructor injection. One of the files of ServicesTests, see ServicesTests/ServicesTests.h.
#include "SharedServices.h"
#include <ichor/services/clock/ManualClock.h>
#include <catch2/generators/catch_generators.hpp>

bool AddEventHandlerDuringEventHandlingService::_addedReg{};

TEST_CASE(SERVICES_TESTS_NAME ": framework services") {
    SERVICES_TESTS_SETUP();

    SECTION("EventStatisticsService losing its clock") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType statsId{};
        ServiceIdType clockId{};
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>();
            clockId = dm.createServiceManager<ChronoClock, IClock>()->getServiceId();
            statsId = dm.createServiceManager<EventStatisticsService, IEventStatisticsService>(Properties{{"ShowStatisticsOnStop", Ichor::v1::make_any<bool>(false)}})->getServiceId();
            dm.createServiceManager<TFFIMPL, ITimerTimerFactory>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        // only to be called on the thread of the dm
        auto statsServiceState = [&]() {
            return dm.getIService(statsId).value()->getServiceState();
        };

        waitOnDm(*queue, [&]() {
            return statsServiceState() == ServiceState::ACTIVE;
        });

        // stops the service, which intercepts every event, and takes the clock out of it
        queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, clockId, true);
        waitOnDm(*queue, [&]() {
            return !dm.getIService(clockId).has_value();
        });

        queue->pushEvent<QuitEvent>(ServiceIdType{0});

        t.join();
    }

    SECTION("EventStatisticsService takes the time from the IClock") {
        // Configured with properties, or with its Config
        auto const withConfig = GENERATE(false, true);
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType statsId{};
        ServiceIdType clockId{};
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>();
            clockId = dm.createServiceManager<ManualClock, IClock>()->getServiceId();
            // not averaged (which moves the statistics) while the test runs
            if(withConfig) {
                statsId = dm.createServiceManager<EventStatisticsService, IEventStatisticsService>(EventStatisticsConfig{.showStatisticsOnStop = false, .averagingInterval = std::chrono::hours(1)})->getServiceId();
            } else {
                statsId = dm.createServiceManager<EventStatisticsService, IEventStatisticsService>(Properties{{"ShowStatisticsOnStop", Ichor::v1::make_any<bool>(false)}, {"AveragingIntervalMs", Ichor::v1::make_any<uint64_t>(3'600'000)}})->getServiceId();
            }
            dm.createServiceManager<TFFIMPL, ITimerTimerFactory>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        waitOnDm(*queue, [&]() {
            return dm.getIService(statsId).value()->getServiceState() == ServiceState::ACTIVE;
        });

        // the event takes as long as the clock moves while it's handled
        std::chrono::steady_clock::time_point handled{};
        runOnDm(*queue, [&]() {
            auto &clock = *static_cast<ManualClock*>(dm.getService<IClock>(clockId)->first);
            clock.advance(500us);
            handled = clock.steadyNow();
        });
        runOnDm(*queue, [&]() {
            // Stops after services with the default deadline, to catch their events
            REQUIRE(dm.getIService(statsId).value()->getServiceDeadline() == DEFAULT_DEADLINE * 2);
            auto const &statistics = dm.getService<IEventStatisticsService>(statsId)->first->getRecentStatistics();
            auto const runFunctionStatistics = statistics.find(RunFunctionEvent::TYPE);
            REQUIRE(runFunctionStatistics != statistics.end());
            auto const handledNs = std::chrono::duration_cast<std::chrono::nanoseconds>(handled.time_since_epoch()).count();
            REQUIRE(std::ranges::any_of(runFunctionStatistics->second, [handledNs](StatisticEntry const &entry) {
                return entry.timestamp == handledNs && entry.processingTimeRequired == 500'000;
            }));
        });

        queue->pushEvent<QuitEvent>(ServiceIdType{0});

        t.join();
    }

    SECTION("Add event handler during event handling") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<AddEventHandlerDuringEventHandlingService>();
            dm.createServiceManager<AddEventHandlerDuringEventHandlingService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<TestEvent>(ServiceIdType{0});

        runForOrQueueEmpty(dm);

        queue->pushEvent<QuitEvent>(ServiceIdType{0});

        t.join();
    }

    SECTION("Services can keep the functions the framework calls private") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<PrivateHandlersService, IPrivateHandlersService>();
            dm.createServiceManager<UselessService, IUselessService>();
            dm.createServiceManager<DependencyService<IUselessService, DependencyFlags::ALLOW_MULTIPLE>, ICountService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<TestEvent>(ServiceIdType{0});

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto services = dm.getStartedServices<IPrivateHandlersService>();

            REQUIRE(services.size() == 1);
            REQUIRE(services[0]->getDependencyCount() == 1);
            REQUIRE(services[0]->getTrackerRequestCount() >= 1);
            REQUIRE(services[0]->getHandledEventCount() == 1);
            REQUIRE(services[0]->getPreInterceptedCount() == 1);
            REQUIRE(services[0]->getPostInterceptedCount() == 1);

            queue->pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();
    }

    SECTION("LoggerAdmin removes logger when service is gone") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType svcId{};
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>();
            svcId = dm.createServiceManager<RequestsLoggingService, IRequestsLoggingService>()->getServiceId();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            DisplayServices(dm);
#if defined(TEST_URING) || defined(TEST_SDEVENT)
            REQUIRE(dm.getServiceCount() == 7);
#else
            REQUIRE(dm.getServiceCount() == 6);
#endif

            dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, svcId, true);
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            DisplayServices(dm);
#if defined(TEST_URING) || defined(TEST_SDEVENT)
            REQUIRE(dm.getServiceCount() == 5);
#else
            REQUIRE(dm.getServiceCount() == 4);
#endif

            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();
    }

    SECTION("ConstructorInjectionService basic test") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType svcId{};
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>();
            dm.createServiceManager<DependencyService<IUselessService, DependencyFlags::ALLOW_MULTIPLE>, ICountService>();
            auto service = dm.createServiceManager<ConstructorInjectionTestService, IConstructorInjectionTestService>();
            svcId = service->getServiceId();
            static_assert(std::is_same_v<decltype(service), ServiceProtectedPointer<IService>>);
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            DisplayServices(dm);

            DisplayServices(dm);
#if defined(TEST_URING) || defined(TEST_SDEVENT)
            REQUIRE(dm.getServiceCount() == 8);
#else
            REQUIRE(dm.getServiceCount() == 7);
#endif
            auto svcs = dm.getAllServicesOfType<IConstructorInjectionTestService>();
            REQUIRE(svcs.size() == 1);
            REQUIRE(svcs[0].second.getServiceId() == svcId);

            dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, svcId, true);
        });

        runForOrQueueEmpty(dm);

        // the qemu setup used in build.sh is not fast enough to have the test pass.
#ifdef ICHOR_AARCH64
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
#endif

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            DisplayServices(dm);
            DisplayServices(dm);
#if defined(TEST_URING) || defined(TEST_SDEVENT)
            REQUIRE(dm.getServiceCount() == 6);
#else
            REQUIRE(dm.getServiceCount() == 5);
#endif

            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();
    }

    SECTION("ConstructorInjectionQuitService") {
        ServiceIdType dbgSvcId{};
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<ConstructorInjectionQuitService>();
            dbgSvcId = dm.createServiceManager<DebugService, IDebugService>()->getServiceId();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        auto start = std::chrono::steady_clock::now();
        while(queue->is_running()) {
            std::this_thread::sleep_for(10ms);
            auto now = std::chrono::steady_clock::now();
            if(now - start >= 10s) {
                queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
                    auto dbgSvc = dm.getService<IDebugService>(dbgSvcId);
                    REQUIRE(dbgSvc);
                    dbgSvc->first->printServices();
                });
                std::this_thread::sleep_for(10ms);
                break;
            }
        }

        auto now = std::chrono::steady_clock::now();
        REQUIRE(now - start < 10s);

        t.join();
    }

    SECTION("ConstructorInjectionQuitService2") {
        std::thread t([]() {
#if defined(TEST_URING)
            auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
            auto queue = std::make_unique<QIMPL>(500);
#endif
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            auto &dm = queue->getManager();
            dm.createServiceManager<ConstructorInjectionQuitService2>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        t.join();
    }

    SECTION("ConstructorInjectionQuitService3") {
        std::thread t([]() {
#if defined(TEST_URING)
            auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
            auto queue = std::make_unique<QIMPL>(500);
#endif
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            auto &dm = queue->getManager();
            dm.createServiceManager<ConstructorInjectionQuitService3>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        t.join();
    }

    SECTION("ConstructorInjectionQuitService4") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        Ichor::v1::Detail::_local_dm = nullptr;
        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<ConstructorInjectionQuitService4>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            DisplayServices(dm);
#if defined(TEST_URING) || defined(TEST_SDEVENT)
            REQUIRE(dm.getServiceCount() == 4);
#else
            REQUIRE(dm.getServiceCount() == 3);
#endif

            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();
    }
}
