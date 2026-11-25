// Starting and stopping services as their dependencies come and go. ServicesTests is split over this file and those in ServicesTests/, see ServicesTests/ServicesTests.h.
#include "ServicesTests/SharedServices.h"

std::atomic<uint64_t> evtGate;
std::unique_ptr<Ichor::AsyncManualResetEvent> testEvt;
#if defined(TEST_URING)
tl::optional<v1::Version> emulateKernelVersion;
#endif

TEST_CASE(SERVICES_TESTS_NAME ": dependencies") {
    SERVICES_TESTS_SETUP();

    SECTION("QuitOnQuitEvent") {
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
            dm.createServiceManager<UselessService, IUselessService>();
            dm.createServiceManager<QuitOnStartWithDependenciesService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("FailOnStartService") {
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
            dm.createServiceManager<FailOnStartService, IFailOnStartService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto services = dm.getStartedServices<IFailOnStartService>();

            REQUIRE(services.empty());

            auto svcs = dm.getAllServicesOfType<IFailOnStartService>();

            REQUIRE(svcs.size() == 1);
            REQUIRE(svcs[0].first.getStartCount() == 1);

            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("FailOnStartWithDependenciesService") {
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
            dm.createServiceManager<UselessService, IUselessService>();
            dm.createServiceManager<FailOnStartWithDependenciesService, IFailOnStartService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto services = dm.getStartedServices<IFailOnStartService>();

            REQUIRE(services.empty());

            auto svcs = dm.getAllServicesOfType<IFailOnStartService>();

            REQUIRE(svcs.size() == 1);
            REQUIRE(svcs[0].first.getStartCount() == 1);

            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("Required dependencies") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType secondUselessServiceId{};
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
            dm.createServiceManager<UselessService, IUselessService>();
            secondUselessServiceId = dm.createServiceManager<UselessService, IUselessService>()->getServiceId();
            dm.createServiceManager<DependencyService<IUselessService, DependencyFlags::REQUIRED | DependencyFlags::ALLOW_MULTIPLE>, ICountService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 1);
            REQUIRE(services[0]->isRunning());
            REQUIRE(services[0]->getSvcCount() == 2);

            dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, secondUselessServiceId);
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 1);
            REQUIRE(services[0]->isRunning());
            REQUIRE(services[0]->getSvcCount() == 1);

            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("Multiple required dependencies, service starts on first and stops when everything uninjected") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType firstUselessServiceId{};
        ServiceIdType secondUselessServiceId{};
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
            firstUselessServiceId = dm.createServiceManager<UselessService, IUselessService>()->getServiceId();
            dm.createServiceManager<RequiredMultipleService, ICountService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 1);
            REQUIRE(services[0]->isRunning());
            REQUIRE(services[0]->getSvcCount() == 1);

            secondUselessServiceId = dm.createServiceManager<UselessService, IUselessService>()->getServiceId();
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 1);
            REQUIRE(services[0]->isRunning());
            REQUIRE(services[0]->getSvcCount() == 2);

            dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, firstUselessServiceId);
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 1);
            REQUIRE(services[0]->isRunning());
            REQUIRE(services[0]->getSvcCount() == 1);

            dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, secondUselessServiceId);
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 0);

            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("Multiple required dependencies, service starts on all and stops when everything uninjected") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType firstUselessServiceId{};
        ServiceIdType secondUselessServiceId{};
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
            firstUselessServiceId = dm.createServiceManager<UselessService, IUselessService>()->getServiceId();
            dm.createServiceManager<RequiredMultipleService2, ICountService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 0);

            secondUselessServiceId = dm.createServiceManager<UselessService, IUselessService>()->getServiceId();
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 1);
            REQUIRE(services[0]->isRunning());
            REQUIRE(services[0]->getSvcCount() == 2);

            dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, firstUselessServiceId);
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 0);

            dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, secondUselessServiceId);
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 0);

            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("Optional dependencies") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType secondUselessServiceId{};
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
            dm.createServiceManager<UselessService, IUselessService>();
            secondUselessServiceId = dm.createServiceManager<UselessService, IUselessService>()->getServiceId();
            dm.createServiceManager<DependencyService<IUselessService, DependencyFlags::ALLOW_MULTIPLE>, ICountService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 1);

            REQUIRE(services[0]->getSvcCount() == 2);
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, secondUselessServiceId);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 1);

            REQUIRE(services[0]->getSvcCount() == 1);

            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();

        REQUIRE_FALSE(dm.isRunning());
    }

    SECTION("Mixing services should not cause UB") {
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
            dm.createServiceManager<MixServiceOne, IMixOne, IMixTwo>();
            dm.createServiceManager<MixServiceTwo, IMixOne, IMixTwo>();
            dm.createServiceManager<MixServiceThree, IMixOne, IMixTwo>();
            dm.createServiceManager<MixServiceFour, IMixOne, IMixTwo>();
            dm.createServiceManager<MixServiceFive, IMixOne, IMixTwo>();
            dm.createServiceManager<MixServiceSix, IMixOne, IMixTwo>();
            dm.createServiceManager<CheckMixService, ICountService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        t.join();
    }

    SECTION("A service that was stopped and started again is still told about its dependencies going away") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType uselessId{};
        ServiceIdType depSvcId{};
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
            uselessId = dm.createServiceManager<UselessService, IUselessService>()->getServiceId();
            depSvcId = dm.createServiceManager<DependencyService<IUselessService, DependencyFlags::REQUIRED>, ICountService>()->getServiceId();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        // only to be called on the thread of the dm
        auto depState = [&]() {
            return dm.getIService(depSvcId).value()->getServiceState();
        };
        auto injectedIntoDep = [&]() {
            return dm.getService<ICountService>(depSvcId)->first->getSvcCount();
        };

        waitOnDm(*queue, [&]() {
            return depState() == ServiceState::ACTIVE;
        });

        // stopped, not removed: it keeps its dependency
        queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, depSvcId);
        waitOnDm(*queue, [&]() {
            return depState() == ServiceState::INSTALLED;
        });
        runOnDm(*queue, [&]() {
            REQUIRE(injectedIntoDep() == 1);
        });

        queue->pushEvent<StartServiceEvent>(ServiceIdType{0}, depSvcId);
        waitOnDm(*queue, [&]() {
            return depState() == ServiceState::ACTIVE;
        });

        // the dependency going away has to stop the service and take the dependency out of it, or it would use a stopped service.
        // Not removed: removing a dependency also removes the services it stops.
        queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, uselessId);
        waitOnDm(*queue, [&]() {
            return dm.getIService(uselessId).value()->getServiceState() == ServiceState::INSTALLED;
        });
        runOnDm(*queue, [&]() {
            REQUIRE(depState() == ServiceState::INSTALLED);
            REQUIRE(injectedIntoDep() == 0);
        });

        queue->pushEvent<StartServiceEvent>(ServiceIdType{0}, uselessId);
        queue->pushEvent<StartServiceEvent>(ServiceIdType{0}, depSvcId);
        waitOnDm(*queue, [&]() {
            return depState() == ServiceState::ACTIVE;
        });
        runOnDm(*queue, [&]() {
            REQUIRE(injectedIntoDep() == 1);
        });

        // a stopped service that still has its dependency can be removed, after which the dependency doesn't count it as a dependee anymore
        queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, depSvcId);
        waitOnDm(*queue, [&]() {
            return depState() == ServiceState::INSTALLED;
        });
        queue->pushEvent<RemoveServiceEvent>(ServiceIdType{0}, depSvcId);
        waitOnDm(*queue, [&]() {
            return !dm.getIService(depSvcId).has_value();
        });
        runOnDm(*queue, [&]() {
            REQUIRE(dm.getDependentsForService(uselessId).empty());
        });

        queue->pushEvent<QuitEvent>(ServiceIdType{0});

        t.join();
    }

    SECTION("A service that was stopped manually isn't started by its dependencies until it is started manually") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType uselessId{};
        ServiceIdType depSvcId{};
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
            uselessId = dm.createServiceManager<UselessService, IUselessService>()->getServiceId();
            depSvcId = dm.createServiceManager<DependencyService<IUselessService, DependencyFlags::REQUIRED>, ICountService>()->getServiceId();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        // only to be called on the thread of the dm
        auto depState = [&]() {
            return dm.getIService(depSvcId).value()->getServiceState();
        };
        auto uselessState = [&]() {
            return dm.getIService(uselessId).value()->getServiceState();
        };
        auto injectedIntoDep = [&]() {
            return dm.getService<ICountService>(depSvcId)->first->getSvcCount();
        };

        waitOnDm(*queue, [&]() {
            return depState() == ServiceState::ACTIVE;
        });

        queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, depSvcId);
        waitOnDm(*queue, [&]() {
            return depState() == ServiceState::INSTALLED;
        });

        // the stopped service is told that its dependency goes away
        queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, uselessId);
        waitOnDm(*queue, [&]() {
            return uselessState() == ServiceState::INSTALLED;
        });
        runOnDm(*queue, [&]() {
            REQUIRE(injectedIntoDep() == 0);
        });

        // and gets it back when it comes back, but stays stopped. The dependency is injected, and the service would have been started,
        // in the DependencyOnlineEvent that makes the dependency ACTIVE.
        queue->pushEvent<StartServiceEvent>(ServiceIdType{0}, uselessId);
        waitOnDm(*queue, [&]() {
            return uselessState() == ServiceState::ACTIVE;
        });
        runOnDm(*queue, [&]() {
            REQUIRE(injectedIntoDep() == 1);
            REQUIRE(depState() == ServiceState::INSTALLED);
        });

        // starting it manually makes it follow its dependencies again: stopped when one goes away, started when it comes back
        queue->pushEvent<StartServiceEvent>(ServiceIdType{0}, depSvcId);
        waitOnDm(*queue, [&]() {
            return depState() == ServiceState::ACTIVE;
        });
        queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, uselessId);
        waitOnDm(*queue, [&]() {
            return uselessState() == ServiceState::INSTALLED;
        });
        runOnDm(*queue, [&]() {
            REQUIRE(depState() == ServiceState::INSTALLED);
            REQUIRE(injectedIntoDep() == 0);
        });
        queue->pushEvent<StartServiceEvent>(ServiceIdType{0}, uselessId);
        waitOnDm(*queue, [&]() {
            return depState() == ServiceState::ACTIVE;
        });

        // also when it was started manually while its dependency was missing
        queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, depSvcId);
        waitOnDm(*queue, [&]() {
            return depState() == ServiceState::INSTALLED;
        });
        queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, uselessId);
        waitOnDm(*queue, [&]() {
            return uselessState() == ServiceState::INSTALLED;
        });
        queue->pushEvent<StartServiceEvent>(ServiceIdType{0}, depSvcId);
        runOnDm(*queue, [&]() {
            REQUIRE(depState() == ServiceState::INSTALLED);
        });
        queue->pushEvent<StartServiceEvent>(ServiceIdType{0}, uselessId);
        waitOnDm(*queue, [&]() {
            return depState() == ServiceState::ACTIVE;
        });

        queue->pushEvent<QuitEvent>(ServiceIdType{0});

        t.join();
    }

    SECTION("RemoveAfterAwaitedStopService") {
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
            dm.createServiceManager<RemoveAfterAwaitedStopService<true>, IRemoveAfterAwaitedStopService>();
            dm.createServiceManager<UselessService, IUselessService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        t.join();
    }

    SECTION("RemoveAfterAwaitedStopService with dependee") {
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
            dm.createServiceManager<RemoveAfterAwaitedStopService<false>, IRemoveAfterAwaitedStopService>();
            dm.createServiceManager<UselessService, IUselessService>();
            dm.createServiceManager<DependingOnRemoveAfterAwaitedStopService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        t.join();
    }

    SECTION("Dependency going offline while a dependee's stop is suspended stays until that stop is done") {
        StopUsingDependencyService::dependencyPresentAfterSuspending = false;
        StopUsingDependencyService::removedWhileStopping = false;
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
            dm.createServiceManager<StopUsingDependencyService>();
            dm.createServiceManager<UselessService, IUselessService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        t.join();

        REQUIRE(StopUsingDependencyService::dependencyPresentAfterSuspending);
        REQUIRE(!StopUsingDependencyService::removedWhileStopping);
    }

    SECTION("Dependency retains dependees while async dependencyOffline runs") {
        using namespace std::chrono_literals;

        ServiceIdType providerId{};
        testEvt = std::make_unique<AsyncManualResetEvent>();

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
            providerId = dm.createServiceManager<UselessService, IUselessService>()->getServiceId();
            dm.createServiceManager<AwaitingDependencyService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, providerId, true);
        });

        auto start = std::chrono::steady_clock::now();
        while(evtGate.load(std::memory_order_acquire) == 0) {
            std::this_thread::sleep_for(100us);
            REQUIRE(std::chrono::steady_clock::now() - start < 5s);
        }

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto deps = dm.getDependentsForService(providerId);
            REQUIRE_FALSE(deps.empty());
            testEvt->set();

            queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&dm, providerId]() {
                auto deps2 = dm.getDependentsForService(providerId);
                REQUIRE(deps2.empty());
            });
        });

        queue->pushEvent<QuitEvent>(ServiceIdType{0});

        t.join();
    }
}
