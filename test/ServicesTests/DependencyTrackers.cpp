// Services tracking the requests for their interface, and broadcasting to them. One of the files of ServicesTests, see ServicesTests/ServicesTests.h.
#include "ServicesTests.h"
#include "../TestServices/UselessService.h"
#include "../TestServices/DependencyService.h"
#include "../TestServices/DependencyTrackerService.h"
#include "../TestServices/AsyncDependencyTrackerService.h"
#include "../TestServices/AsyncBroadcastService.h"

TEST_CASE(SERVICES_TESTS_NAME ": dependency trackers") {
    SERVICES_TESTS_SETUP();

    SECTION("Multiple dependency trackers") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType trackerSvcId{};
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
            dm.createServiceManager<DependencyTrackerService<IUselessService, UselessService, IUselessService>>();
            trackerSvcId = dm.createServiceManager<DependencyTrackerService<IUselessService, UselessService2, IUselessService>>()->getServiceId();
            depSvcId = dm.createServiceManager<DependencyService<IUselessService, DependencyFlags::ALLOW_MULTIPLE>, ICountService>()->getServiceId();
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
            REQUIRE(dm.getServiceCount() == 8);
#else
            REQUIRE(dm.getServiceCount() == 7);
#endif
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 1);
            REQUIRE(services[0]->isRunning());
            REQUIRE(services[0]->getSvcCount() == 2);


            queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, depSvcId, true);
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            DisplayServices(dm);
#if defined(TEST_URING) || defined(TEST_SDEVENT)
            REQUIRE(dm.getServiceCount() == 5);
#else
            REQUIRE(dm.getServiceCount() == 4);
#endif
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 0);

            queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, trackerSvcId, true);
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            DisplayServices(dm);
            DisplayServices(dm);
#if defined(TEST_URING) || defined(TEST_SDEVENT)
            REQUIRE(dm.getServiceCount() == 4);
#else
            REQUIRE(dm.getServiceCount() == 3);
#endif
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 0);

            depSvcId = dm.createServiceManager<DependencyService<IUselessService, DependencyFlags::ALLOW_MULTIPLE>, ICountService>()->getServiceId();
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            DisplayServices(dm);
            DisplayServices(dm);
#if defined(TEST_URING) || defined(TEST_SDEVENT)
            REQUIRE(dm.getServiceCount() == 6);
#else
            REQUIRE(dm.getServiceCount() == 5);
#endif
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 1);
            REQUIRE(services[0]->isRunning());
            REQUIRE(services[0]->getSvcCount() == 1);

            queue->pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();
    }

    SECTION("Async multiple dependency trackers") {
        auto queue = std::make_unique<QIMPL>(500);
        auto &dm = queue->getManager();
        ServiceIdType trackerSvcId{};
        ServiceIdType depSvcId{};
        testEvt = std::make_unique<AsyncManualResetEvent>();
        Ichor::v1::Detail::_local_dm = nullptr;
        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<AsyncDependencyTrackerService<IUselessService, UselessService, IUselessService>>();
            trackerSvcId = dm.createServiceManager<AsyncDependencyTrackerService<IUselessService, UselessService2, IUselessService>>()->getServiceId();
            depSvcId = dm.createServiceManager<DependencyService<IUselessService, DependencyFlags::ALLOW_MULTIPLE>, ICountService>()->getServiceId();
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
            REQUIRE(dm.getServiceCount() == 6);
#else
            REQUIRE(dm.getServiceCount() == 5);
#endif
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 1);
            REQUIRE(services[0]->isRunning());
            REQUIRE(services[0]->getSvcCount() == 0);

            testEvt->set();
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            DisplayServices(dm);
#if defined(TEST_URING) || defined(TEST_SDEVENT)
            REQUIRE(dm.getServiceCount() == 8);
#else
            REQUIRE(dm.getServiceCount() == 7);
#endif
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 1);
            REQUIRE(services[0]->isRunning());
            REQUIRE(services[0]->getSvcCount() == 2);

            testEvt->reset();

            queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, depSvcId, true);
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            DisplayServices(dm);
#if defined(TEST_URING) || defined(TEST_SDEVENT)
            REQUIRE(dm.getServiceCount() == 7);
#else
            REQUIRE(dm.getServiceCount() == 6);
#endif
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 0);

            testEvt->set();
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            DisplayServices(dm);
#if defined(TEST_URING) || defined(TEST_SDEVENT)
            REQUIRE(dm.getServiceCount() == 5);
#else
            REQUIRE(dm.getServiceCount() == 4);
#endif
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 0);

            queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, trackerSvcId, true);
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            DisplayServices(dm);
            DisplayServices(dm);
#if defined(TEST_URING) || defined(TEST_SDEVENT)
            REQUIRE(dm.getServiceCount() == 4);
#else
            REQUIRE(dm.getServiceCount() == 3);
#endif
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 0);

            depSvcId = dm.createServiceManager<DependencyService<IUselessService, DependencyFlags::ALLOW_MULTIPLE>, ICountService>()->getServiceId();
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            DisplayServices(dm);
            DisplayServices(dm);
#if defined(TEST_URING) || defined(TEST_SDEVENT)
            REQUIRE(dm.getServiceCount() == 6);
#else
            REQUIRE(dm.getServiceCount() == 5);
#endif
            auto services = dm.getStartedServices<ICountService>();

            REQUIRE(services.size() == 1);
            REQUIRE(services[0]->isRunning());
            REQUIRE(services[0]->getSvcCount() == 1);

            queue->pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();
    }

    SECTION("Async Multiple Broadcast Handlers") {
        auto queue = std::make_unique<QIMPL>(500);
        auto &dm = queue->getManager();
        testEvt = std::make_unique<AsyncManualResetEvent>();
        Ichor::v1::Detail::_local_dm = nullptr;
        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_URING)
            REQUIRE(queue->createEventLoop());
#elif defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<AsyncBroadcastService, IAsyncBroadcastService>();
            dm.createServiceManager<AsyncBroadcastService, IAsyncBroadcastService>();
            dm.createServiceManager<AsyncBroadcastService, IAsyncBroadcastService>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
            DisplayServices(dm);
            auto services = dm.getStartedServices<IAsyncBroadcastService>();

            REQUIRE(services.size() == 3);
            for (auto &svc: services) {
                REQUIRE(svc->getFinishedCalls() == 0);
                REQUIRE(svc->getFinishedPosts() == 0);
            }

            for (auto &svc: services) {
                co_await svc->postEvent();
            }

            co_return {};
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            DisplayServices(dm);
            auto services = dm.getStartedServices<IAsyncBroadcastService>();

            REQUIRE(services.size() == 3);
            for (auto &svc: services) {
                REQUIRE(svc->getFinishedCalls() == 0);
                REQUIRE(svc->getFinishedPosts() == 0);
            }

            testEvt->set();
            for (auto &svc: services) {
                REQUIRE(svc->getFinishedCalls() == 1);
                REQUIRE(svc->getFinishedPosts() == 0);
            }
        });

        runForOrQueueEmpty(dm);

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            DisplayServices(dm);
            auto services = dm.getStartedServices<IAsyncBroadcastService>();

            for (auto &svc: services) {
                REQUIRE(svc->getFinishedCalls() == 3);
                REQUIRE(svc->getFinishedPosts() == 1);
            }

            dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
        });

        t.join();
    }
}
