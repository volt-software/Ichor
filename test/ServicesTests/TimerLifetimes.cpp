// Who owns timers, and what happens to them when they, their service or their factory go away. One of the files of ServicesTests, see ServicesTests/ServicesTests.h.
#include "SharedServices.h"
#include <array>

TEST_CASE(SERVICES_TESTS_NAME ": timer lifetimes") {
    SERVICES_TESTS_SETUP();

    SECTION("TimerRefs own their timer") {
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
            svcId = dm.createServiceManager<TimerFactoryUserService, ITimerFactoryUserService>()->getServiceId();
            dm.createServiceManager<TFFIMPL>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        auto const start = std::chrono::steady_clock::now();
        std::atomic<bool> svcStarted{};
        while(!svcStarted.load(std::memory_order_acquire)) {
            queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
                auto svc = dm.getIService(svcId);
                if(svc && (*svc)->getServiceState() == ServiceState::ACTIVE) {
                    svcStarted.store(true, std::memory_order_release);
                }
            });
            std::this_thread::sleep_for(1ms);
            REQUIRE(std::chrono::steady_clock::now() - start < 10s);
        }

        // Runs fn on the thread of the dm, the TimerRefs are only used there
        auto onDm = [&](auto fn) {
            std::atomic<bool> done{};
            queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
                auto svc = dm.getService<ITimerFactoryUserService>(svcId);
                REQUIRE(svc);
                fn(svc->first->getTimerFactory());
                done.store(true, std::memory_order_release);
            });
            while(!done.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(500us);
                REQUIRE(std::chrono::steady_clock::now() - start < 10s);
            }
        };
        auto createdTimers = [&]() {
            size_t amount{};
            onDm([&](ITimerFactory &factory) {
                amount = factory.getCreatedTimers().size();
            });
            return amount;
        };
        auto waitForCreatedTimers = [&](size_t amount) {
            while(createdTimers() != amount) {
                std::this_thread::sleep_for(1ms);
                REQUIRE(std::chrono::steady_clock::now() - start < 10s);
            }
        };
        std::atomic<uint64_t> fired{};
        auto waitForFired = [&](uint64_t amount, std::chrono::milliseconds timeout) {
            auto const waitStart = std::chrono::steady_clock::now();
            while(fired.load(std::memory_order_acquire) < amount) {
                std::this_thread::sleep_for(500us);
                REQUIRE(std::chrono::steady_clock::now() - waitStart < timeout);
            }
        };
        auto createCountingTimer = [&fired](ITimerFactory &factory, std::chrono::milliseconds interval) {
            auto timer = factory.createTimer();
            timer.setChronoInterval(interval);
            timer.setCallback([&fired]() {
                fired.fetch_add(1, std::memory_order_acq_rel);
            });
            return timer;
        };

        tl::optional<TimerRef> timer;
        tl::optional<TimerRef> copy;

        // copies share ownership
        onDm([&](ITimerFactory &factory) {
            timer = createCountingTimer(factory, 1ms);
            REQUIRE(timer->startTimer());
            copy = *timer;
        });
        waitForFired(fired.load(std::memory_order_acquire) + 3, 5'000ms);
        REQUIRE(createdTimers() == 1);

        onDm([&](ITimerFactory &) {
            timer.reset();
        });
        waitForFired(fired.load(std::memory_order_acquire) + 3, 5'000ms);
        REQUIRE(createdTimers() == 1);

        // the last one stops and destroys it
        onDm([&](ITimerFactory &) {
            copy.reset();
        });
        waitForCreatedTimers(0);
        auto const firedWhenDestroyed = fired.load(std::memory_order_acquire);
        std::this_thread::sleep_for(20ms);
        REQUIRE(fired.load(std::memory_order_acquire) == firedWhenDestroyed);

        // also when it was only just started
        onDm([&](ITimerFactory &factory) {
            auto justStarted = createCountingTimer(factory, 1ms);
            REQUIRE(justStarted.startTimer());
        });
        waitForCreatedTimers(0);

        // a stopped one is destroyed right away
        onDm([&](ITimerFactory &factory) {
            static_cast<void>(createCountingTimer(factory, 1ms));
            REQUIRE(factory.getCreatedTimers().empty());
        });

        // a timer destroyed through its factory leaves its TimerRefs without a timer
        onDm([&](ITimerFactory &factory) {
            timer = createCountingTimer(factory, 1ms);
            REQUIRE(factory.destroyTimerIfStopped(timer->getTimerId()));
            REQUIRE(factory.getCreatedTimers().empty());
            timer.reset();
        });

        // a detached timer keeps running until its factory stops
        onDm([&](ITimerFactory &factory) {
            auto detached = createCountingTimer(factory, 1ms);
            REQUIRE(detached.startTimer());
            detached.detach();
        });
        waitForFired(fired.load(std::memory_order_acquire) + 3, 5'000ms);
        REQUIRE(createdTimers() == 1);

        // changing the interval and stopping a running timer take effect right away, not after the old interval
        // the detached timer keeps incrementing fired, so this one counts by itself
        std::atomic<uint64_t> shortenedFired{};
        onDm([&](ITimerFactory &factory) {
            timer = factory.createTimer();
            timer->setChronoInterval(10'000ms);
            timer->setCallback([&shortenedFired]() {
                shortenedFired.fetch_add(1, std::memory_order_acq_rel);
            });
            REQUIRE(timer->startTimer());
        });
        onDm([&](ITimerFactory &) {
            timer->setChronoInterval(1ms);
        });
        auto const shortenedAt = std::chrono::steady_clock::now();
        while(shortenedFired.load(std::memory_order_acquire) == 0) {
            std::this_thread::sleep_for(500us);
            REQUIRE(std::chrono::steady_clock::now() - shortenedAt < 2s);
        }

        std::atomic<bool> stopped{};
        onDm([&](ITimerFactory &) {
            timer->setChronoInterval(10'000ms);
            REQUIRE(timer->stopTimer([&stopped]() {
                stopped.store(true, std::memory_order_release);
            }));
        });
        auto const stoppedAt = std::chrono::steady_clock::now();
        while(!stopped.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(500us);
            REQUIRE(std::chrono::steady_clock::now() - stoppedAt < 500ms);
        }

        onDm([&](ITimerFactory &) {
            timer.reset();
        });
        REQUIRE(createdTimers() == 1);

        queue->pushEvent<QuitEvent>(ServiceIdType{0});

        t.join();
    }

    SECTION("Timer factory factories can be restarted") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType svcId{};
        ServiceIdType tffId{};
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
            svcId = dm.createServiceManager<TimerFactoryUserService, ITimerFactoryUserService>()->getServiceId();
            tffId = dm.createServiceManager<TFFIMPL>()->getServiceId();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        auto isActive = [&](ServiceIdType id) {
            auto svc = dm.getIService(id);
            return svc && (*svc)->getServiceState() == ServiceState::ACTIVE;
        };

        waitOnDm(*queue, [&]() {
            return isActive(svcId);
        });

        // Stopping it stops and removes the factories it created, which stops the services using them. Depending on the queue, the DM
        // also removes those services.
        queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, tffId);
        waitOnDm(*queue, [&]() {
            return dm.getIService(tffId).value()->getServiceState() == ServiceState::INSTALLED && !isActive(svcId);
        });

        // started again, it creates factories for services requesting one again
        queue->pushEvent<StartServiceEvent>(ServiceIdType{0}, tffId);
        waitOnDm(*queue, [&]() {
            return isActive(tffId);
        });
        runOnDm(*queue, [&]() {
            svcId = dm.createServiceManager<TimerFactoryUserService, ITimerFactoryUserService>()->getServiceId();
        });
        waitOnDm(*queue, [&]() {
            return isActive(svcId);
        });
        runOnDm(*queue, [&]() {
            auto timer = dm.getService<ITimerFactoryUserService>(svcId)->first->getTimerFactory().createTimer();
            REQUIRE(timer.getState() == TimerState::STOPPED);
        });

        queue->pushEvent<QuitEvent>(ServiceIdType{0});

        t.join();
    }

    SECTION("Restarting a service doesn't leave its old timers behind") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType statsId{};
        ServiceIdType tffId{};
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
            dm.createServiceManager<ChronoClock, IClock>();
            statsId = dm.createServiceManager<EventStatisticsService, IEventStatisticsService>(Properties{{"ShowStatisticsOnStop", Ichor::v1::make_any<bool>(false)}})->getServiceId();
            tffId = dm.createServiceManager<TFFIMPL, ITimerTimerFactory>()->getServiceId();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        // only to be called on the thread of the dm
        auto timersOfStatsService = [&]() -> size_t {
            auto tff = dm.getService<ITimerTimerFactory>(tffId);
            REQUIRE(tff);
            for(auto factoryId : tff->first->getCreatedTimerFactoryIds()) {
                auto factory = dm.getService<ITimerFactory>(factoryId);
                if(factory && factory->first->getRequestingServiceId() == statsId) {
                    return factory->first->getCreatedTimers().size();
                }
            }
            return 0;
        };
        auto statsServiceState = [&]() {
            return dm.getIService(statsId).value()->getServiceState();
        };

        waitOnDm(*queue, [&]() {
            return statsServiceState() == ServiceState::ACTIVE;
        });
        runOnDm(*queue, [&]() {
            REQUIRE(timersOfStatsService() == 1);
        });

        // stopped, not removed: its timer factory stays, the timer of the service goes
        queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, statsId);
        waitOnDm(*queue, [&]() {
            return statsServiceState() == ServiceState::INSTALLED && timersOfStatsService() == 0;
        });

        queue->pushEvent<StartServiceEvent>(ServiceIdType{0}, statsId);
        waitOnDm(*queue, [&]() {
            return statsServiceState() == ServiceState::ACTIVE;
        });
        runOnDm(*queue, [&]() {
            REQUIRE(timersOfStatsService() == 1);
        });

        queue->pushEvent<QuitEvent>(ServiceIdType{0});

        t.join();
    }

#if !defined(TEST_URING)
    SECTION("Stopping or destroying a Timer right after starting it") {
        auto queue = std::make_unique<QIMPL>(500);
        auto &dm = queue->getManager();
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        auto makeTimer = [&]() {
            auto timer = std::make_unique<Timer>(ScopedServiceProxy<IEventQueue*>{queue.get(), ServiceIdType{0}}, 1, ServiceIdType{0});
            timer->setChronoInterval(10s);
            timer->setCallback([]() {});
            return timer;
        };

        // Its thread may not have gotten to run yet, the timer is then STARTING. Repeated to make that likely.
        constexpr uint64_t repeats = 200;
        std::atomic<uint64_t> stopped{};
        std::vector<std::unique_ptr<Timer>> timers;
        runOnDm(*queue, [&]() {
            for(uint64_t i = 0; i < repeats; i++) {
                auto &timer = timers.emplace_back(makeTimer());
                REQUIRE(timer->startTimer());
                REQUIRE(timer->stopTimer([&stopped]() {
                    stopped.fetch_add(1, std::memory_order_acq_rel);
                }));
            }
        });
        auto const stoppedAt = std::chrono::steady_clock::now();
        while(stopped.load(std::memory_order_acquire) < repeats) {
            std::this_thread::sleep_for(500us);
            REQUIRE(std::chrono::steady_clock::now() - stoppedAt < 5s);
        }
        runOnDm(*queue, [&]() {
            for(auto &timer : timers) {
                REQUIRE(timer->getState() == TimerState::STOPPED);
            }
            timers.clear();
        });

        // destroying it doesn't wait for the thread forever
        runOnDm(*queue, [&]() {
            for(uint64_t i = 0; i < repeats; i++) {
                auto destroyed = makeTimer();
                REQUIRE(destroyed->startTimer());
            }
        });

        queue->pushEvent<QuitEvent>(ServiceIdType{0});

        t.join();
    }

    SECTION("Timer stop callbacks given while earlier ones are pending run after them") {
        auto queue = std::make_unique<QIMPL>(500);
        auto &dm = queue->getManager();
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
            Ichor::v1::Detail::_local_dm = &dm;
#if defined(TEST_SDEVENT)
            auto *loop = queue->createEventLoop();
            REQUIRE(loop);
#endif
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        std::unique_ptr<Timer> timer;
        // only used on the thread of the dm
        std::vector<int> order;
        std::atomic<uint64_t> called{};
        runOnDm(*queue, [&]() {
            timer = std::make_unique<Timer>(ScopedServiceProxy<IEventQueue*>{queue.get(), ServiceIdType{0}}, 1, ServiceIdType{0});
            timer->setChronoInterval(10s);
            timer->setCallback([]() {});
            REQUIRE(timer->startTimer());
            REQUIRE(timer->stopTimer([&]() {
                order.push_back(1);
                called.fetch_add(1, std::memory_order_acq_rel);
            }));

            // The thread stops and pushes an event calling the stop callback, which can't run while this event runs.
            auto const start = std::chrono::steady_clock::now();
            while(timer->getState() != TimerState::STOPPED) {
                std::this_thread::sleep_for(100us);
                REQUIRE(std::chrono::steady_clock::now() - start < 1s);
            }

            REQUIRE(!timer->stopTimer([&]() {
                order.push_back(2);
                called.fetch_add(1, std::memory_order_acq_rel);
            }));
            REQUIRE(order.empty());
        });

        auto const start = std::chrono::steady_clock::now();
        while(called.load(std::memory_order_acquire) < 2) {
            std::this_thread::sleep_for(500us);
            REQUIRE(std::chrono::steady_clock::now() - start < 1s);
        }
        runOnDm(*queue, [&]() {
            REQUIRE(order == std::vector<int>{1, 2});
            // once they ran, stop callbacks are called right away again
            bool calledRightAway{};
            REQUIRE(!timer->stopTimer([&calledRightAway]() {
                calledRightAway = true;
            }));
            REQUIRE(calledRightAway);
            timer.reset();
        });

        queue->pushEvent<QuitEvent>(ServiceIdType{0});

        t.join();
    }
#endif

    SECTION("Services that have to stop can wait for their timers") {
        using Waits = TimerWaitingService::Waits;
        enum class Stops : uint8_t { EVERYTHING, FACTORY, SERVICE };

        auto const check = [&](Waits waits, Stops stops) {
#if defined(TEST_URING)
            auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
            auto queue = std::make_unique<QIMPL>(500);
#endif
            auto &dm = queue->getManager();
            ServiceIdType svcId{};
            ServiceIdType tffId{};
            std::atomic<bool> waiting{};
            std::atomic<uint64_t> finished{};
            std::atomic<bool> svcStopped{};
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
                svcId = dm.createServiceManager<TimerWaitingService>(TimerWaitingService::Config{.waits = waits, .waiting = &waiting, .finished = &finished, .stopped = &svcStopped})->getServiceId();
                tffId = dm.createServiceManager<TFFIMPL>()->getServiceId();
                queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
                int r = sd_event_loop(loop);
                REQUIRE(r >= 0);
#endif
            });

            waitForRunning(dm);
            auto const waitFor = [](std::atomic<bool> const &flag) {
                auto const start = std::chrono::steady_clock::now();
                while(!flag) {
                    std::this_thread::sleep_for(1ms);
                    REQUIRE(std::chrono::steady_clock::now() - start < 10s);
                }
            };
            waitFor(waiting);
            if(waits == Waits::IN_OVERLAPPING_CALLBACKS) {
                // until they overlap
                std::this_thread::sleep_for(50ms);
            }

            if(stops != Stops::EVERYTHING) {
                queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, stops == Stops::FACTORY ? tffId : svcId);
                waitFor(svcStopped);
            }
            queue->pushEvent<QuitEvent>(ServiceIdType{0});
            waitFor(svcStopped);
            t.join();
            REQUIRE(finished >= 1);
        };

        constexpr std::array<std::pair<Waits, std::string_view>, 4> allWaits{{
            {Waits::IN_COROUTINE, "in a coroutine"}, {Waits::IN_START, "in start()"}, {Waits::IN_STOP, "in stop()"}, {Waits::IN_OVERLAPPING_CALLBACKS, "in overlapping callbacks"}}};
        constexpr std::array<std::pair<Stops, std::string_view>, 3> allStops{{
            {Stops::EVERYTHING, "quitting"}, {Stops::FACTORY, "stopping the timer factory factory"}, {Stops::SERVICE, "stopping the service"}}};
        for(auto const &[waits, where] : allWaits) {
            for(auto const &[stops, when] : allStops) {
                DYNAMIC_SECTION(where << ", " << when) {
                    check(waits, stops);
                }
            }
        }
    }

    SECTION("Created timers can be requested") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500);
#endif
        auto &dm = queue->getManager();
        ServiceIdType creatingSvcId1{};
        ServiceIdType creatingSvcId2{};
        ServiceIdType creatingSvcId3{};
        ServiceIdType tffSvcId{};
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
            creatingSvcId1 = dm.createServiceManager<CreateTimerService<1>>()->getServiceId();
            creatingSvcId2 = dm.createServiceManager<CreateTimerService<2>>()->getServiceId();
            creatingSvcId3 = dm.createServiceManager<CreateTimerService<3>>()->getServiceId();
            tffSvcId = dm.createServiceManager<TFFIMPL, ITimerTimerFactory>()->getServiceId();
            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        waitForRunning(dm);

        runForOrQueueEmpty(dm);

        auto start = std::chrono::steady_clock::now();
        while(evtGate.load(std::memory_order_acquire) < 6) {
            std::this_thread::sleep_for(500us);
            auto now = std::chrono::steady_clock::now();
            REQUIRE(now - start < 10s);
        }

        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto ret = dm.getService<ITimerTimerFactory>(tffSvcId);
            REQUIRE(ret);
            auto factoryIds = ret->first->getCreatedTimerFactoryIds();
            REQUIRE(factoryIds.size() == 3);
            auto getCorrectFactory = [](auto &dm2, auto &ids, ServiceIdType id) -> tl::optional<std::pair<ITimerFactory*, IService*>> {
                auto factory = dm2.template getService<ITimerFactory>(ids[0]);
                if(factory->first->getRequestingServiceId() == id) {
                    return factory;
                }
                factory = dm2.template getService<ITimerFactory>(ids[1]);
                if(factory->first->getRequestingServiceId() == id) {
                    return factory;
                }
                factory = dm2.template getService<ITimerFactory>(ids[2]);
                if(factory->first->getRequestingServiceId() == id) {
                    return factory;
                }
                REQUIRE(false);
                return {};
            };

            auto factory1 = getCorrectFactory(dm, factoryIds, creatingSvcId1);
            auto factory2 = getCorrectFactory(dm, factoryIds, creatingSvcId2);
            auto factory3 = getCorrectFactory(dm, factoryIds, creatingSvcId3);

            auto timers1 = factory1->first->getCreatedTimers();
            auto timers2 = factory2->first->getCreatedTimers();
            auto timers3 = factory3->first->getCreatedTimers();

            auto reqTimer = factory1->first->getTimerById(timers1[0]->getTimerId());
            REQUIRE(reqTimer);
            REQUIRE((*reqTimer)->getTimerId() == timers1[0]->getTimerId());

            REQUIRE(timers1.size() == 1);
            REQUIRE(timers2.size() == 2);
            REQUIRE(timers3.size() == 3);

            dm.getEventQueue().pushEvent<QuitEvent>(tffSvcId);
        });

        t.join();
    }

    SECTION("Timers call their callback with their deadline") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
        using TimerType = IOUringTimer;
        using QueueType = IIOUringQueue;
#else
        auto queue = std::make_unique<QIMPL>(500);
        using TimerType = Timer;
        using QueueType = IEventQueue;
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
            // only used on this thread
            std::unique_ptr<TimerType> timer = std::make_unique<TimerType>(ScopedServiceProxy<QueueType*>{queue.get(), ServiceIdType{0}}, 1, ServiceIdType{0});
            auto const push = [&queue](RelativeDeadline deadline, std::function<void()> fn) {
                queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, deadline, std::move(fn));
            };
            std::string order{};
            push(100ms, [&]() {
                timer->setFireOnce(true);
                timer->setChronoInterval(1ms);
                timer->setCallback([&order]() { order += 't'; });
                timer->setDeadline(20s);
                REQUIRE(timer->getDeadline() == 20s);
                REQUIRE(timer->startTimer());

                // Has expired by the time that these are handled. Gives the event loop a few turns to notice.
                for(int i = 0; i < 5; i++) {
                    push(1s, []() { std::this_thread::sleep_for(10ms); });
                }
                push(10s, [&order]() { order += '1'; });
                push(40s, [&]() {
                    order += '2';
                    timer->stopTimer({});
                });
                push(50s, [&]() {
                    timer.reset();
                    queue->pushEvent<QuitEvent>(ServiceIdType{0});
                });
            });

            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
            REQUIRE(order == "1t2");
        });

        t.join();
    }

    SECTION("Timers don't call their callback anymore after their stop callback") {
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
        using TimerType = IOUringTimer;
        using QueueType = IIOUringQueue;
#else
        auto queue = std::make_unique<QIMPL>(500);
        using TimerType = Timer;
        using QueueType = IEventQueue;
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
            // only used on this thread
            std::unique_ptr<TimerType> timer = std::make_unique<TimerType>(ScopedServiceProxy<QueueType*>{queue.get(), ServiceIdType{0}}, 1, ServiceIdType{0});
            std::string order{};
            timer->setCallback([&order]() { order += 'e'; });
            timer->setDeadline(1s);
            auto const push = [&queue](RelativeDeadline deadline, std::function<void()> fn) {
                queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, deadline, std::move(fn));
            };
            // The expiries are still waiting to be handled, and the stop callback is more urgent than they were
            auto const stop = [&](std::function<void()> next) {
                REQUIRE(order.empty());
                timer->setDeadline(1ms);
                timer->stopTimer([&order, &push, next = std::move(next)]() {
                    order += 's';
                    // After the expiries that would still be waiting
                    push(2s, next);
                });
            };

            // One that has nothing to wait for. A Timer can also be stopped before its thread gets to it.
            auto const stopRightAfterStarting = [&]() {
                REQUIRE(order.size() >= 2);
                REQUIRE(order.find('s') == order.size() - 1);
                order.clear();
                timer->setFireOnce(true);
                timer->setDeadline(1s);
                REQUIRE(timer->startTimer(true));
                stop([&]() {
#if defined(TEST_URING)
                    REQUIRE(order == "es");
#else
                    REQUIRE((order == "es" || order == "s"));
#endif
                    timer.reset();
                    queue->pushEvent<QuitEvent>(ServiceIdType{0});
                });
            };

            // One that expires, given a few turns of the event loop to do so
            uint32_t turns{};
            std::function<void()> const waitUntilExpired = [&]() {
                std::this_thread::sleep_for(3ms);
                if(++turns < 5) {
                    push(100ms, waitUntilExpired);
                } else {
                    stop(stopRightAfterStarting);
                }
            };
            push(100ms, [&]() {
                timer->setChronoInterval(2ms);
                REQUIRE(timer->startTimer());
                waitUntilExpired();
            });

            queue->start(CaptureSigInt);
#if defined(TEST_SDEVENT)
            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
#endif
        });

        t.join();
    }
}
