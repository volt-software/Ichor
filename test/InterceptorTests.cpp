#include "Common.h"
#include "TestServices/InterceptorService.h"
#include "TestServices/EventHandlerService.h"
#include "TestServices/AddInterceptorDuringEventHandlingService.h"
#include "TestEvents.h"
#include "TestServices/UselessService.h"
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/events/RunFunctionEvent.h>

using namespace Ichor;

bool AddInterceptorDuringEventHandlingService::_addedPreIntercept{};
bool AddInterceptorDuringEventHandlingService::_addedPostIntercept{};
bool AddInterceptorDuringEventHandlingService::_addedPreInterceptAll{};
bool AddInterceptorDuringEventHandlingService::_addedPostInterceptAll{};

TEST_CASE("InterceptorTests: Intercept TestEvent unprocessed") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<InterceptorService<TestEvent>, IInterceptorService>();
        queue->start(CaptureSigInt);
    });

    waitForRunning(dm);

    queue->pushEvent<TestEvent>(ServiceIdType{0});

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        auto services = dm.getStartedServices<IInterceptorService>();

        REQUIRE(services.size() == 1);

        auto &pre = services[0]->getPreinterceptedCounters();
        auto &post = services[0]->getPostinterceptedCounters();
        auto &un = services[0]->getUnprocessedInterceptedCounters();

        REQUIRE(pre.find(TestEvent::TYPE) != end(pre));
        REQUIRE(pre.find(TestEvent::TYPE)->second == 1);
        REQUIRE(post.find(TestEvent::TYPE) == end(post));
        REQUIRE(un.find(TestEvent::TYPE) != end(un));
        REQUIRE(un.find(TestEvent::TYPE)->second == 1);

        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();

    REQUIRE_FALSE(dm.isRunning());
}

TEST_CASE("InterceptorTests: Intercept TestEvent processed") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<InterceptorService<TestEvent>, IInterceptorService>();
        dm.createServiceManager<EventHandlerService<TestEvent>, IEventHandlerService>();
        queue->start(CaptureSigInt);
    });

    waitForRunning(dm);

    queue->pushEvent<TestEvent>(ServiceIdType{0});

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        auto services = dm.getStartedServices<IInterceptorService>();

        REQUIRE(services.size() == 1);

        auto &pre = services[0]->getPreinterceptedCounters();
        auto &post = services[0]->getPostinterceptedCounters();
        auto &un = services[0]->getUnprocessedInterceptedCounters();

        REQUIRE(pre.find(TestEvent::TYPE) != end(pre));
        REQUIRE(pre.find(TestEvent::TYPE)->second == 1);
        REQUIRE(post.find(TestEvent::TYPE) != end(post));
        REQUIRE(post.find(TestEvent::TYPE)->second == 1);
        REQUIRE(un.find(TestEvent::TYPE) == end(un));

        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();

    REQUIRE_FALSE(dm.isRunning());
}

TEST_CASE("InterceptorTests: Intercept prevent handling") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<InterceptorService<TestEvent, false>, IInterceptorService>();
        dm.createServiceManager<EventHandlerService<TestEvent>, IEventHandlerService>();
        queue->start(CaptureSigInt);
    });

    waitForRunning(dm);

    queue->pushEvent<TestEvent>(ServiceIdType{0});

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        auto interceptorServices = dm.getStartedServices<IInterceptorService>();
        auto eventHandlerServices = dm.getStartedServices<IEventHandlerService>();

        REQUIRE(interceptorServices.size() == 1);
        REQUIRE(eventHandlerServices.size() == 1);

        auto &pre = interceptorServices[0]->getPreinterceptedCounters();
        auto &post = interceptorServices[0]->getPostinterceptedCounters();
        auto &un = interceptorServices[0]->getUnprocessedInterceptedCounters();

        REQUIRE(pre.find(TestEvent::TYPE) != end(pre));
        REQUIRE(pre.find(TestEvent::TYPE)->second == 1);
        REQUIRE(post.find(TestEvent::TYPE) == end(post));
        REQUIRE(un.find(TestEvent::TYPE) != end(un));
        REQUIRE(un.find(TestEvent::TYPE)->second == 1);

        REQUIRE(eventHandlerServices[0]->getHandledEvents().empty());

        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();

    REQUIRE_FALSE(dm.isRunning());
}

TEST_CASE("InterceptorTests: Intercept all Events") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<InterceptorService<Event>, IInterceptorService>();
        queue->start(CaptureSigInt);
    });

    waitForRunning(dm);

    runForOrQueueEmpty(dm);

    // Handled with an InsertServiceEvent and a ReconcileEvent
    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        dm.createServiceManager<UselessService>();
    });

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        auto services = dm.getStartedServices<IInterceptorService>();

        REQUIRE(services.size() == 1);

        auto &pre = services[0]->getPreinterceptedCounters();
        auto &post = services[0]->getPostinterceptedCounters();
        auto &un = services[0]->getUnprocessedInterceptedCounters();

        auto const count = [](auto const &counters, uint64_t type) {
            auto const counter = counters.find(type);
            return counter == end(counters) ? uint64_t{0} : counter->second;
        };

        REQUIRE(count(pre, InsertServiceEvent::TYPE) == 1);
        REQUIRE(count(post, InsertServiceEvent::TYPE) == 1);
        REQUIRE(count(pre, ReconcileEvent::TYPE) == 1);
        REQUIRE(count(post, ReconcileEvent::TYPE) == 1);
        // The second one is this one, still being handled
        REQUIRE(count(pre, RunFunctionEvent::TYPE) == 2);
        REQUIRE(count(post, RunFunctionEvent::TYPE) == 1);
        REQUIRE(pre.size() == 3);
        REQUIRE(un.empty());

        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();

    REQUIRE_FALSE(dm.isRunning());
}

TEST_CASE("InterceptorTests: Multiple interceptors") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<InterceptorService<Event>, IInterceptorService>();
        dm.createServiceManager<InterceptorService<Event>, IInterceptorService>();
        queue->start(CaptureSigInt);
    });

    waitForRunning(dm);

    runForOrQueueEmpty(dm);

    // Handled with an InsertServiceEvent and a ReconcileEvent
    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        dm.createServiceManager<UselessService>();
    });

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        auto services = dm.getStartedServices<IInterceptorService>();

        REQUIRE(services.size() == 2);

        for(uint32_t i = 0; i < 2; i++) {
            auto &pre = services[i]->getPreinterceptedCounters();
            auto &post = services[i]->getPostinterceptedCounters();
            auto &un = services[i]->getUnprocessedInterceptedCounters();

            auto const count = [](auto const &counters, uint64_t type) {
                auto const counter = counters.find(type);
                return counter == end(counters) ? uint64_t{0} : counter->second;
            };

            REQUIRE(count(pre, InsertServiceEvent::TYPE) == 1);
            REQUIRE(count(post, InsertServiceEvent::TYPE) == 1);
            REQUIRE(count(pre, ReconcileEvent::TYPE) == 1);
            REQUIRE(count(post, ReconcileEvent::TYPE) == 1);
            // The second one is this one, still being handled
            REQUIRE(count(pre, RunFunctionEvent::TYPE) == 2);
            REQUIRE(count(post, RunFunctionEvent::TYPE) == 1);
            REQUIRE(pre.size() == 3);
            REQUIRE(un.empty());
        }

        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();

    REQUIRE_FALSE(dm.isRunning());
}

TEST_CASE("InterceptorTests: Add interceptors during intercept") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<AddInterceptorDuringEventHandlingService>();
        queue->start(CaptureSigInt);
    });

    waitForRunning(dm);

    runForOrQueueEmpty(dm);

    queue->pushEvent<TestEvent>(ServiceIdType{0});

    runForOrQueueEmpty(dm);

    queue->pushEvent<QuitEvent>(ServiceIdType{0});

    t.join();

    REQUIRE_FALSE(dm.isRunning());
}

TEST_CASE("InterceptorTests: Remove interceptors during intercept") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<AddInterceptorDuringEventHandlingService>();
        queue->start(CaptureSigInt);
    });

    waitForRunning(dm);

    runForOrQueueEmpty(dm);

    queue->pushEvent<TestEvent>(ServiceIdType{0});

    runForOrQueueEmpty(dm);

    queue->pushEvent<QuitEvent>(ServiceIdType{0});

    t.join();

    REQUIRE_FALSE(dm.isRunning());
}

TEST_CASE("InterceptorTests: Remove interceptors leaves others intact") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    ServiceIdType svcId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        svcId = dm.createServiceManager<InterceptorService<TestEvent>, IInterceptorService>()->getServiceId();
        dm.createServiceManager<InterceptorService<TestEvent>, IInterceptorService>();
        queue->start(CaptureSigInt);
    });

    waitForRunning(dm);

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, svcId, true);
    });

    runForOrQueueEmpty(dm);

    queue->pushEvent<TestEvent>(ServiceIdType{0});

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        auto services = dm.getStartedServices<IInterceptorService>();

        REQUIRE(services.size() == 1);

        auto &pre = services[0]->getPreinterceptedCounters();
        auto &post = services[0]->getPostinterceptedCounters();
        auto &un = services[0]->getUnprocessedInterceptedCounters();

        // One of the services will see a StartServiceEvent, but we won't check it here
        REQUIRE(pre.size() >= 1);
        REQUIRE(pre.find(TestEvent::TYPE) != end(pre));
        REQUIRE(pre.find(TestEvent::TYPE)->second == 1);
        REQUIRE(post.find(TestEvent::TYPE) == end(post));
        REQUIRE(un.find(TestEvent::TYPE) != end(un));
        REQUIRE(un.find(TestEvent::TYPE)->second == 1);

        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();

    REQUIRE_FALSE(dm.isRunning());
}

namespace {
    std::atomic<bool> flagServiceStarted{};

    struct SetsFlagOnStartService final : public AdvancedService<SetsFlagOnStartService> {
        SetsFlagOnStartService() = default;

        Task<tl::expected<void, Ichor::StartError>> start() final {
            flagServiceStarted.store(true, std::memory_order_release);
            co_return {};
        }
    };
}

TEST_CASE("InterceptorTests: interceptors can't prevent handling internal events, only the others") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    flagServiceStarted = false;
    bool testEventPostIntercepted{};
    bool testEventProcessed{true};
    bool insertProcessed{};

    // Prevents handling everything, except the QuitEvent so that the test always ends
    auto interceptor = dm.registerGlobalEventInterceptor<Event>([](Event const &evt) -> bool {
        return evt.get_type() == QuitEvent::TYPE ? AllowOthersHandling : PreventOthersHandling;
    }, [&](Event const &evt, bool processed) {
        if(evt.get_type() == TestEvent::TYPE) {
            testEventPostIntercepted = true;
            testEventProcessed = processed;
        } else if(evt.get_type() == InsertServiceEvent::TYPE) {
            insertProcessed = processed;
        }
    });

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<EventHandlerService<TestEvent>, IEventHandlerService>();
        dm.createServiceManager<SetsFlagOnStartService>();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);
    queue->pushEvent<TestEvent>(ServiceIdType{0});
    runForOrQueueEmpty(dm);
    queue->pushEvent<QuitEvent>(ServiceIdType{0});

    t.join();

    REQUIRE(flagServiceStarted.load(std::memory_order_acquire));
    REQUIRE(insertProcessed);
    REQUIRE(testEventPostIntercepted);
    REQUIRE_FALSE(testEventProcessed);
}
