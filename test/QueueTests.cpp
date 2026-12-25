#include "Common.h"
#include <ichor/ScopeGuard.h>
#include <ichor/coroutines/Task.h>
#include <ichor/coroutines/YieldIfUrgent.h>
#include <ichor/events/RunFunctionEvent.h>
#include <catch2/generators/catch_generators.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <csignal>
#include "TestEvents.h"
#include "TestServices/UselessService.h"
#include <ichor/event_queues/CondVarQueue.h>
#ifdef ICHOR_USE_SDEVENT
#include <ichor/event_queues/SdeventQueue.h>
#endif
#ifdef ICHOR_USE_LIBURING
#include <ichor/event_queues/IOUringQueue.h>
#include <ichor/stl/LinuxUtils.h>
#include "TestServices/IOUringSleepService.h"
#endif
#ifdef __linux__
#include <unistd.h>
#endif
#ifdef ICHOR_USE_BOOST_BEAST
#include <ichor/event_queues/BoostAsioQueue.h>
#endif

// running this inside docker for aarch64 may cause problems, but we still want to test compilation on those setups
#if defined(ICHOR_USE_LIBURING) && !(defined(ICHOR_SKIP_EXTERNAL_TESTS) && defined(ICHOR_AARCH64))
#define TEST_IOURING
#endif

#ifdef TEST_IOURING
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/dependency_management/AdvancedService.h>
#include <ichor/ichor_liburing.h>
#include <vector>
#include <algorithm>
#include <sys/wait.h>

namespace {
    /// Runs fn in a forked child, true if the child aborted (e.g. std::terminate from a hardening check).
    template <typename F>
    bool abortsInChild(F &&fn) {
        pid_t const pid = fork();
        if(pid == 0) {
            fn();
            _exit(0);
        }
        int status{};
        waitpid(pid, &status, 0);
        return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
    }

    struct CountedEvent final : public Event {
        explicit CountedEvent(uint64_t _id, ServiceIdType _originatingService, Deadline _deadline) noexcept :
                Event(_id, _originatingService, _deadline) {
            created++;
        }
        // Every instance is counted, so a queue that copies or moves an event doesn't look like it leaks or destroys one twice
        CountedEvent(const CountedEvent &o) : Event(o) {
            created++;
        }
        CountedEvent(CountedEvent &&o) noexcept : Event(std::move(o)) {
            created++;
        }
        CountedEvent& operator=(const CountedEvent&) = delete;
        CountedEvent& operator=(CountedEvent&&) = delete;
        ~CountedEvent() final {
            destroyed++;
        }

        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr std::string_view get_name() const noexcept final {
            return NAME;
        }
        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr NameHashType get_type() const noexcept final {
            return TYPE;
        }

        static constexpr NameHashType TYPE = typeNameHash<CountedEvent>();
        static constexpr std::string_view NAME = typeName<CountedEvent>();
        static inline std::atomic<uint64_t> created{};
        static inline std::atomic<uint64_t> destroyed{};
    };

    /// Pushes an event while stopping, which happens while handling the queue's last batch of events on quit.
    struct PushesEventOnStopService final : public AdvancedService<PushesEventOnStopService> {
        PushesEventOnStopService() = default;

        Task<void> stop() final {
            GetThreadLocalEventQueue().pushEvent<CountedEvent>(getServiceId());
            co_return;
        }
    };
}
#endif

TEST_CASE("QueueTests") {

    SECTION("CondVarQueue") {
        auto queue = std::make_unique<CondVarQueue>();
        auto &dm = queue->getManager();

#if ICHOR_EXCEPTIONS_ENABLED
        REQUIRE_THROWS(queue->pushEventInternal(nullptr));
#endif

        REQUIRE(queue->empty());
        REQUIRE(queue->size() == 0);
        REQUIRE(!queue->shouldQuit());

#if ICHOR_EXCEPTIONS_ENABLED
        REQUIRE_NOTHROW(queue->pushEventInternal(std::make_unique<TestEvent>(0, ServiceIdType{0}, Deadline::fromNow(1ms))));
#else
        queue->pushEventInternal(std::make_unique<TestEvent>(0, ServiceIdType{0}, Deadline::fromNow(1ms)));
#endif

        REQUIRE(!queue->empty());
        REQUIRE(queue->size() == 1);

        queue->quit();

        REQUIRE(!queue->empty());
        REQUIRE(queue->size() == 1);
        REQUIRE(queue->shouldQuit());
    }

//     SECTION("Delete of uninitialized queues") {
//         auto f = []() {
//             std::array<CondVarQueue, 8> queues{};
//         };
// #if ICHOR_EXCEPTIONS_ENABLED
//         REQUIRE_NOTHROW(f());
// #else
//         f();
// #endif
//     }

#ifdef ICHOR_USE_SDEVENT
    SECTION("SdeventQueue") {
        auto queue = std::make_unique<SdeventQueue>();
        auto &dm = queue->getManager();

        Ichor::v1::Detail::_local_dm = &dm;

#if ICHOR_EXCEPTIONS_ENABLED
        REQUIRE_THROWS(queue->pushEventInternal(nullptr));
        REQUIRE_THROWS(queue->empty());
        REQUIRE_THROWS(queue->size());
#endif

        auto loop = queue->createEventLoop();

        REQUIRE(queue->empty());
        REQUIRE(queue->size() == 0);
        REQUIRE(!queue->shouldQuit());

        queue->quit();

        REQUIRE(queue->shouldQuit());
    }

    SECTION("SdeventQueue Live") {
        std::atomic<DependencyManager*> _dm{};
        std::thread t([&] {
            auto queue = std::make_unique<SdeventQueue>();
            auto &dm = queue->getManager();
            _dm.store(&dm, std::memory_order_release);

            auto *loop = queue->createEventLoop();
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<UselessService>();
            queue->start(DoNotCaptureSigInt);

            int r = sd_event_loop(loop);
            REQUIRE(r >= 0);
        });

        while(_dm.load(std::memory_order_acquire) == nullptr) {
            std::this_thread::sleep_for(1ms);
        }
        auto *dm = _dm.load(std::memory_order_acquire);

        dm->runForOrQueueEmpty();

        REQUIRE(dm->isRunning());

#if ICHOR_EXCEPTIONS_ENABLED
        try {
#endif
            dm->getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
#if ICHOR_EXCEPTIONS_ENABLED
        } catch(const std::exception &e) {
            fmt::print("exception: {}\n", e.what());
            throw;
        }
#endif

        t.join();
    }
#endif

#ifdef ICHOR_USE_BOOST_BEAST
    SECTION("BoostAsioQueue") {
        auto queue = std::make_unique<BoostAsioQueue>();
        auto &dm = queue->getManager();

        Ichor::v1::Detail::_local_dm = &dm;

        // REQUIRE_THROWS(queue->pushEventInternal(nullptr));
        // REQUIRE_THROWS(queue->empty());
        // REQUIRE_THROWS(queue->size());

        REQUIRE(queue->empty());
        REQUIRE(queue->size() == 0);
        REQUIRE(!queue->shouldQuit());

        queue->quit();

        REQUIRE(queue->shouldQuit());
    }

    SECTION("BoostAsioQueue Live") {
        std::atomic<DependencyManager*> _dm{};
        std::thread t([&] {
            auto queue = std::make_unique<BoostAsioQueue>();
            auto &dm = queue->getManager();
            _dm.store(&dm, std::memory_order_release);

            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<UselessService>();
            queue->start(DoNotCaptureSigInt);
        });

        while(_dm.load(std::memory_order_acquire) == nullptr) {
            std::this_thread::sleep_for(1ms);
        }
        auto *dm = _dm.load(std::memory_order_acquire);

        dm->runForOrQueueEmpty();

        REQUIRE(dm->isRunning());

#if ICHOR_EXCEPTIONS_ENABLED
        try {
#endif
            dm->getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
#if ICHOR_EXCEPTIONS_ENABLED
        } catch(const std::exception &e) {
            fmt::print("exception: {}\n", e.what());
            throw;
        }
#endif

        t.join();
    }
#endif

#ifdef TEST_IOURING
    SECTION("IOUringQueue") {
        auto queue = std::make_unique<IOUringQueue>();
        auto &dm = queue->getManager();

        Ichor::v1::Detail::_local_dm = &dm;

//        REQUIRE_THROWS(queue->pushEventInternal(nullptr));
//        REQUIRE_THROWS(queue->empty());
//        REQUIRE_THROWS(queue->size());

        REQUIRE(queue->createEventLoop());
        REQUIRE(queue->empty());
        REQUIRE(queue->size() == 0);
        REQUIRE(!queue->shouldQuit());
    }

    SECTION("IOUringQueue provided buffer of 4 GiB") {
        auto version = Ichor::v1::kernelVersion();
        REQUIRE(version);
        if(version < Version{.major=5, .minor=19, .patch=0}) {
            SKIP("provided buffer rings require kernel 5.19");
        }

        auto queue = std::make_unique<IOUringQueue>(10, 10'000);
        REQUIRE(queue->createEventLoop());

        {
            // 32768 entries of 128 KiB: the size of the whole buffer does not fit in 32 bits
            constexpr unsigned short entries = 32768;
            constexpr unsigned int entryBufferSize = 128 * 1024;
            auto buf = queue->createProvidedBuffer(entries, entryBufferSize);
            if constexpr (sizeof(size_t) < 8) {
                REQUIRE(!buf);
                REQUIRE(buf.error() == IOError::MESSAGE_SIZE_TOO_BIG);
            } else {
                REQUIRE(buf);
                auto lastEntry = buf->readMemory(entries - 1);
                REQUIRE(lastEntry.size() == entryBufferSize);
                // Only readable if the last entry is part of the allocation
                volatile char lastByte = lastEntry.back();
                (void)lastByte;
            }
        }
    }

    SECTION("IOUringQueue provided buffer entries outside of the buffer terminate") {
        auto version = Ichor::v1::kernelVersion();
        REQUIRE(version);
        if(version < Version{.major=5, .minor=19, .patch=0}) {
            SKIP("provided buffer rings require kernel 5.19");
        }

        auto queue = std::make_unique<IOUringQueue>(10, 10'000);
        REQUIRE(queue->createEventLoop());

        {
            constexpr unsigned short entries = 8;
            auto buf = queue->createProvidedBuffer(entries, 4096);
            REQUIRE(buf);
            REQUIRE(!abortsInChild([&]() { (void)buf->readMemory(entries - 1); }));
            // The bounds are checked with ICHOR_ASSERT, without hardening or internal debugging these would just be out of bounds
            if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                REQUIRE(abortsInChild([&]() { (void)buf->readMemory(entries); }));
                REQUIRE(abortsInChild([&]() { buf->markEntryAvailableAgain(entries); }));
            }
        }
    }

    SECTION("IOUringQueue provided buffer frees its memory when registering it fails") {
        auto version = Ichor::v1::kernelVersion();
        REQUIRE(version);
        if(version < Version{.major=5, .minor=19, .patch=0}) {
            SKIP("provided buffer rings require kernel 5.19");
        }

        auto queue = std::make_unique<IOUringQueue>(10, 10'000);
        auto ring = queue->createEventLoop();
        REQUIRE(ring);

        // Take the buffer group id createProvidedBuffer will use next, so that registering its ring fails. A leak shows up in the sanitizer builds.
        constexpr unsigned short entries = 8;
        int ret{};
        auto *takenBufRing = io_uring_setup_buf_ring(ring->get(), entries, 1, 0, &ret);
        REQUIRE(takenBufRing != nullptr);

        auto buf = queue->createProvidedBuffer(entries, 4096);
        REQUIRE(!buf);

        io_uring_free_buf_ring(ring->get(), takenBufRing, entries, 1);
    }

    SECTION("IOUringQueue Live") {
        auto version = Ichor::v1::kernelVersion();

        REQUIRE(version);
        if(version < Version{.major=5, .minor=18, .patch=0}) {
            return;
        }

        auto queue = std::make_unique<IOUringQueue>(10, 10'000);
        std::atomic<DependencyManager*> _dm{};
        Ichor::v1::Detail::_local_dm = nullptr;
        std::thread t([&] {
            REQUIRE(queue->createEventLoop());
            auto &dm = queue->getManager();
            Ichor::v1::Detail::_local_dm = &dm;
            _dm.store(&dm, std::memory_order_release);

            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<UselessService>();
            queue->start(DoNotCaptureSigInt);
        });

        while(_dm.load(std::memory_order_acquire) == nullptr) {
            std::this_thread::sleep_for(1ms);
        }
        auto *dm = _dm.load(std::memory_order_acquire);

        dm->runForOrQueueEmpty();

        REQUIRE(dm->isRunning());

#if ICHOR_EXCEPTIONS_ENABLED
        try {
#endif
            dm->getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
#if ICHOR_EXCEPTIONS_ENABLED
        } catch(const std::exception &e) {
            fmt::print("exception: {}\n", e.what());
            throw;
        }
#endif

        auto start = std::chrono::steady_clock::now();
        while(queue->is_running()) {
            std::this_thread::sleep_for(10ms);
            auto now = std::chrono::steady_clock::now();
            REQUIRE(now - start < 10s);
        }

        t.join();
    }

    SECTION("IOUringQueue Sleep") {
        auto queue = std::make_unique<IOUringQueue>(10, 10'000);
        std::atomic<DependencyManager*> _dm{};
        Ichor::v1::Detail::_local_dm = nullptr;
        std::thread t([&] {
            REQUIRE(queue->createEventLoop());
            auto &dm = queue->getManager();
            Ichor::v1::Detail::_local_dm = &dm;
            _dm.store(&dm, std::memory_order_release);
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<IOUringSleepService>();
            queue->start(DoNotCaptureSigInt);
        });

        auto start = std::chrono::steady_clock::now();
        while(queue->is_running()) {
            std::this_thread::sleep_for(10ms);
            auto now = std::chrono::steady_clock::now();
            REQUIRE(now - start < 10s);
        }

        t.join();
    }

    SECTION("IOUringQueue more in-flight requests than pooled events") {
        constexpr uint32_t ringSize = 32;
        constexpr uint32_t requests = ringSize * 4;
        auto queue = std::make_unique<TemplateIOUringQueue<ringSize>>(10, 10'000);
        __kernel_timespec ts{};
        ts.tv_nsec = 1'000'000;
        uint32_t completed{};
        uint32_t timedOut{};
        Ichor::v1::Detail::_local_dm = nullptr;
        std::thread t([&] {
            REQUIRE(queue->createEventLoop());
            auto &dm = queue->getManager();
            Ichor::v1::Detail::_local_dm = &dm;
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();

            // all timeouts are in flight at the same time, so the pool of ringSize events is exhausted
            for(uint32_t i = 0; i < requests; ++i) {
                auto *sqe = queue->getSqeWithData(ServiceIdType{0}, [&](io_uring_cqe *cqe) {
                    if(cqe->res == -ETIME) {
                        timedOut++;
                    }
                    if(++completed == requests) {
                        queue->pushEvent<QuitEvent>(ServiceIdType{0});
                    }
                });
                io_uring_prep_timeout(sqe, &ts, 0, 0);
            }
            queue->start(DoNotCaptureSigInt);
        });

        t.join();

        REQUIRE(completed == requests);
        REQUIRE(timedOut == requests);
    }

    SECTION("IOUringQueue re-uses released response events in FIFO order, including the ones allocated when the pool ran out") {
        // FIFO, so that the user_data of a finished request isn't handed out again right away: stale ids (e.g. of an expired timeout)
        // would otherwise target an unrelated new request.
        constexpr uint32_t ringSize = 32;
        constexpr uint32_t requests = ringSize * 2;
        auto queue = std::make_unique<TemplateIOUringQueue<ringSize>>(10, 10'000);
        __kernel_timespec ts{};
        ts.tv_nsec = 1'000'000;
        std::vector<uint64_t> releasedOrder;
        std::vector<uint64_t> reacquiredOrder;
        uint32_t completedSecondRound{};
        Ichor::v1::Detail::_local_dm = nullptr;
        std::thread t([&] {
            REQUIRE(queue->createEventLoop());
            auto &dm = queue->getManager();
            Ichor::v1::Detail::_local_dm = &dm;
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();

            for(uint32_t i = 0; i < requests; ++i) {
                auto *sqe = queue->getSqeWithData(ServiceIdType{0}, [&](io_uring_cqe *cqe) {
                    // released right after this callback, in completion order
                    releasedOrder.push_back(cqe->user_data);
                    if(releasedOrder.size() != requests) {
                        return;
                    }
                    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
                        for(uint32_t j = 0; j < requests; ++j) {
                            auto *sqe2 = queue->getSqeWithData(ServiceIdType{0}, [&](io_uring_cqe *) {
                                if(++completedSecondRound == requests) {
                                    queue->pushEvent<QuitEvent>(ServiceIdType{0});
                                }
                            });
                            reacquiredOrder.push_back(sqe2->user_data);
                            io_uring_prep_timeout(sqe2, &ts, 0, 0);
                        }
                    });
                });
                io_uring_prep_timeout(sqe, &ts, 0, 0);
            }
            queue->start(DoNotCaptureSigInt);
        });

        t.join();

        REQUIRE(releasedOrder.size() == requests);
        REQUIRE(reacquiredOrder == releasedOrder);
    }

    SECTION("IOUringQueue keeps the order of events pushed from another thread") {
        auto version = Ichor::v1::kernelVersion();
        REQUIRE(version);
        if(version < Version{.major=5, .minor=18, .patch=0}) {
            SKIP("pushing events from other threads requires kernel 5.18");
        }
        // Pushes from a thread without an IOUringQueue wait for the delivery of each msg_ring. With DEFER_TASKRUN targets the messages
        // are delivered through task_work, which runs newest-first on kernels 6.2 - 6.10, so not waiting reorders them there.
        // On other kernels this passes either way.
        constexpr uint32_t events = 1'000;
        auto queue = std::make_unique<IOUringQueue>(10, 10'000);
        std::vector<uint32_t> order;
        Ichor::v1::Detail::_local_dm = nullptr;
        std::atomic<DependencyManager*> dmPtr{};
        std::thread t([&] {
            REQUIRE(queue->createEventLoop());
            auto &dm = queue->getManager();
            Ichor::v1::Detail::_local_dm = &dm;
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dmPtr.store(&dm, std::memory_order_release);
            queue->start(DoNotCaptureSigInt);
        });

        while(dmPtr.load(std::memory_order_acquire) == nullptr) {
            std::this_thread::sleep_for(1ms);
        }
        waitForRunning(*dmPtr.load(std::memory_order_acquire));

        for(uint32_t i = 0; i < events; ++i) {
            queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&order, i]() {
                order.push_back(i);
            });
        }
        queue->pushEvent<QuitEvent>(ServiceIdType{0});

        t.join();

        REQUIRE(order.size() == events);
        REQUIRE(std::ranges::is_sorted(order));
    }

    SECTION("IOUringQueue keeps the order of events pushed from another IOUringQueue's thread") {
        auto version = Ichor::v1::kernelVersion();
        REQUIRE(version);
        if(version < Version{.major=5, .minor=18, .patch=0}) {
            SKIP("pushing events from other threads requires kernel 5.18");
        }
        // Same as above, from another IOUringQueue's thread, which can't wait for the delivery (two queues pushing to each other would
        // deadlock). Events go through a FIFO, msg_ring only wakes up the target. Only reorders on kernels 6.2 - 6.10 without that.
        constexpr uint32_t events = 1'000;
        // a queue's manager registers itself for the thread constructing it, each queue's thread sets its own below
        auto source = std::make_unique<IOUringQueue>(10, 10'000);
        Ichor::v1::Detail::_local_dm = nullptr;
        auto target = std::make_unique<IOUringQueue>(10, 10'000);
        Ichor::v1::Detail::_local_dm = nullptr;
        std::vector<uint32_t> order;
        std::atomic<DependencyManager*> sourceDm{};
        std::atomic<DependencyManager*> targetDm{};
        std::thread targetThread([&] {
            REQUIRE(target->createEventLoop());
            auto &dm = target->getManager();
            Ichor::v1::Detail::_local_dm = &dm;
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            targetDm.store(&dm, std::memory_order_release);
            target->start(DoNotCaptureSigInt);
        });
        std::thread sourceThread([&] {
            REQUIRE(source->createEventLoop());
            auto &dm = source->getManager();
            Ichor::v1::Detail::_local_dm = &dm;
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            sourceDm.store(&dm, std::memory_order_release);
            source->start(DoNotCaptureSigInt);
        });

        while(sourceDm.load(std::memory_order_acquire) == nullptr || targetDm.load(std::memory_order_acquire) == nullptr) {
            std::this_thread::sleep_for(1ms);
        }
        waitForRunning(*sourceDm.load(std::memory_order_acquire));
        waitForRunning(*targetDm.load(std::memory_order_acquire));

        source->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            for(uint32_t i = 0; i < events; ++i) {
                target->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&order, i]() {
                    order.push_back(i);
                });
            }
            target->pushEvent<QuitEvent>(ServiceIdType{0});
            source->pushEvent<QuitEvent>(ServiceIdType{0});
        });

        targetThread.join();
        sourceThread.join();

        REQUIRE(order.size() == events);
        REQUIRE(std::ranges::is_sorted(order));
    }

    SECTION("IOUringQueue quits while a multishot request keeps completing") {
        auto version = Ichor::v1::kernelVersion();
        REQUIRE(version);
        if(version < Version{.major=6, .minor=4, .patch=0}) {
            SKIP("multishot timeouts require kernel 6.4");
        }
        // a long quit timeout, so that only cancelling the request on quit can make it quit quickly
        auto queue = std::make_unique<IOUringQueue>(10'000, 10'000);
        __kernel_timespec ts{};
        ts.tv_nsec = 50'000;
        std::atomic<uint64_t> completions{};
        Ichor::v1::Detail::_local_dm = nullptr;
        std::atomic<DependencyManager*> dmPtr{};
        std::thread t([&] {
            REQUIRE(queue->createEventLoop());
            auto &dm = queue->getManager();
            Ichor::v1::Detail::_local_dm = &dm;
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            // keeps completing every 50 us, faster than the final loop's wait for no more completions (500 us)
            auto *sqe = queue->getSqeWithData(ServiceIdType{0}, [&completions](io_uring_cqe *) {
                completions++;
            });
            io_uring_prep_timeout(sqe, &ts, 0, IORING_TIMEOUT_MULTISHOT);
            dmPtr.store(&dm, std::memory_order_release);
            queue->start(DoNotCaptureSigInt);
        });

        while(dmPtr.load(std::memory_order_acquire) == nullptr) {
            std::this_thread::sleep_for(1ms);
        }
        waitForRunning(*dmPtr.load(std::memory_order_acquire));
        while(completions.load(std::memory_order_acquire) < 10) {
            std::this_thread::sleep_for(1ms);
        }

        auto const start = std::chrono::steady_clock::now();
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        while(queue->is_running() || dmPtr.load(std::memory_order_acquire)->isRunning()) {
            std::this_thread::sleep_for(1ms);
            REQUIRE(std::chrono::steady_clock::now() - start < 5s);
        }
        t.join();
        // well below the 10 second quit timeout: the final loop must not wait for the multishot request to stop by itself
        REQUIRE(std::chrono::steady_clock::now() - start < 5s);
    }

    SECTION("IOUringQueue rejects SQPOLL rings") {
        io_uring ring{};
        io_uring_params p{};
        p.flags = IORING_SETUP_SQPOLL;
        p.sq_thread_idle = 10;
        // IOUringQueue checks the ring size first, so use the size it expects
        auto ret = io_uring_queue_init_params(2048, &ring, &p);
        if(ret < 0) {
            SKIP("Can't create an SQPOLL ring: " << -ret);
        }
        ScopeGuard sg{[&ring]() {
            io_uring_queue_exit(&ring);
        }};

        auto queue = std::make_unique<IOUringQueue>();
        // the queue assumes sqes are consumed when submitting, a kernel thread consumes them asynchronously with SQPOLL
        REQUIRE(!queue->useEventLoop(&ring));
    }

    SECTION("IOUringQueue rejects rings that it can't use") {
        auto const [entries, flags] = GENERATE(std::pair{1024U, 0U}, std::pair{2048U, static_cast<unsigned int>(IORING_SETUP_CQE32)});
        INFO("entries " << entries << " flags " << flags);
        io_uring ring{};
        if(auto const ret = io_uring_queue_init(entries, &ring, flags); ret < 0) {
            SKIP("Can't create the ring: " << -ret);
        }
        ScopeGuard const exit{[&ring]() noexcept { io_uring_queue_exit(&ring); }};

        auto queue = std::make_unique<IOUringQueue>();
        REQUIRE(!queue->useEventLoop(&ring));
    }

    SECTION("IOUringQueue destroys events pushed while handling its last batch") {
        auto version = Ichor::v1::kernelVersion();
        REQUIRE(version);
        if(version < Version{.major=5, .minor=18, .patch=0}) {
            SKIP("pushing events from other threads requires kernel 5.18");
        }
        CountedEvent::created = 0;
        CountedEvent::destroyed = 0;
        auto queue = std::make_unique<IOUringQueue>(10, 10'000);
        Ichor::v1::Detail::_local_dm = nullptr;
        std::atomic<DependencyManager*> dmPtr{};
        std::thread t([&] {
            REQUIRE(queue->createEventLoop());
            auto &dm = queue->getManager();
            Ichor::v1::Detail::_local_dm = &dm;
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<PushesEventOnStopService>();
            dmPtr.store(&dm, std::memory_order_release);
            queue->start(DoNotCaptureSigInt);
        });

        while(dmPtr.load(std::memory_order_acquire) == nullptr) {
            std::this_thread::sleep_for(1ms);
        }
        waitForRunning(*dmPtr.load(std::memory_order_acquire));
        queue->pushEvent<QuitEvent>(ServiceIdType{0});

        t.join();
        queue.reset();

        REQUIRE(CountedEvent::created >= 1);
        REQUIRE(CountedEvent::destroyed == CountedEvent::created);
    }

#endif
}

namespace {
    /// Runs test on a thread for every queue there is. A test pushes its events before it starts the queue, and one that quits.
    void forEveryQueue(std::function<void(IEventQueue &)> const &test) {
        auto const run = [&test](std::string_view name, std::function<void(std::function<void(IEventQueue &)> const &)> const &withQueue) {
            INFO(name);
            std::thread t([&]() {
                withQueue([&test](IEventQueue &queue) {
                    Ichor::v1::Detail::_local_dm = &queue.getManager();
                    test(queue);
                });
                Ichor::v1::Detail::_local_dm = nullptr;
            });
            t.join();
        };

        run("CondVarQueue", [](auto const &fn) {
            CondVarQueue queue{};
            fn(queue);
        });
#ifdef TEST_IOURING
        run("IOUringQueue", [](auto const &fn) {
            auto queue = std::make_unique<IOUringQueue>(10, 10'000);
            REQUIRE(queue->createEventLoop());
            fn(*queue);
        });
        run("IOUringQueue with the ring of the user", [](auto const &fn) {
            io_uring ring{};
            // Without any flags
            REQUIRE(io_uring_queue_init(2048, &ring, 0) == 0);
            ScopeGuard const exit{[&ring]() noexcept { io_uring_queue_exit(&ring); }};
            auto queue = std::make_unique<IOUringQueue>(10, 10'000);
            REQUIRE(queue->useEventLoop(&ring));
            fn(*queue);
        });
#endif
#ifdef ICHOR_USE_SDEVENT
        run("SdeventQueue", [](auto const &fn) {
            auto queue = std::make_unique<SdeventQueue>();
            auto *loop = queue->createEventLoop();
            fn(*queue);
            REQUIRE(sd_event_get_state(loop) == SD_EVENT_FINISHED);
        });
        run("SdeventQueue with the event loop of the user", [](auto const &fn) {
            sd_event *loop{};
            REQUIRE(sd_event_new(&loop) >= 0);
            ScopeGuard const unref{[loop]() noexcept { sd_event_unref(loop); }};
            auto queue = std::make_unique<SdeventQueue>();
            queue->useEventLoop(loop);
            fn(*queue);
            REQUIRE(sd_event_get_state(loop) == SD_EVENT_FINISHED);
        });
#endif
#ifdef ICHOR_USE_BOOST_BEAST
        run("BoostAsioQueue", [](auto const &fn) {
            BoostAsioQueue queue{};
            fn(queue);
        });
#endif
    }

    /// start() of an SdeventQueue only prepares it, its event loop is run by the user
    void runQueue(IEventQueue &queue, bool captureSigInt = DoNotCaptureSigInt) {
        REQUIRE(queue.start(captureSigInt));
#ifdef ICHOR_USE_SDEVENT
        if(queue.get_queue_name_hash() == typeNameHash<SdeventQueue>()) {
            sd_event_loop(static_cast<SdeventQueue &>(queue).getLoop());
        }
#endif
    }

}

TEST_CASE("QueueTests: queues handle the event with the earliest deadline first") {
    forEveryQueue([](IEventQueue &queue) {
        std::vector<std::string_view> handled{};
        auto const push = [&](RelativeDeadline deadline, std::string_view name) {
            queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, deadline, [&handled, name]() {
                handled.push_back(name);
            });
        };

        // Seconds apart, so that it doesn't matter how long the pushes take
        push(NO_DEADLINE, "none");
        push(1min, "1min");
        queue.pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            handled.emplace_back("default");
        });
        push(20s, "20s");
        // What it pushes is ordered with what is already there
        queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 10s, [&]() {
            handled.emplace_back("10s");
            push(5s, "5s, pushed while handling 10s");
            push(40s, "40s, pushed while handling 10s");
        });
        // Already late. No difference with the others, other than that it goes first.
        push(-1s, "late");
        queue.pushEventWithDeadline<QuitEvent>(ServiceIdType{0}, 2min);
        // After the QuitEvent, not before everything because of an overflow
        queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, Deadline::fromNow(NO_DEADLINE), [&]() {
            handled.emplace_back("none 2");
        });
        runQueue(queue);

        std::vector<std::string_view> const expected{"late", "default", "10s", "5s, pushed while handling 10s", "20s", "40s, pushed while handling 10s", "1min"};
        REQUIRE(handled == expected);
    });
}

TEST_CASE("QueueTests: reserving memory for events doesn't change how they are handled") {
    forEveryQueue([](IEventQueue &queue) {
        static_cast<BaseEventQueue &>(queue).reserveEvents(100);
        std::vector<int> handled{};
        // More than there is room for
        for(int i = 200; i > 0; i--) {
            queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, std::chrono::seconds(i), [&handled, i]() { handled.push_back(i); });
        }
        queue.pushEventWithDeadline<QuitEvent>(ServiceIdType{0}, 1h);
        runQueue(queue);

        REQUIRE(handled.size() == 200);
        REQUIRE(std::ranges::is_sorted(handled));
    });
}

TEST_CASE("QueueTests: queues handle events with the same deadline in the order they were pushed") {
    forEveryQueue([](IEventQueue &queue) {
        std::vector<uint64_t> handled{};
        std::vector<uint64_t> expected{};
        constexpr uint64_t EVENTS = 64;
        auto const now = std::chrono::steady_clock::now();
        auto const deadline = Deadline::after(now, 10ms);

        // Mixed with other deadlines, which move events with the same deadline around in the heap
        for(uint64_t i = 0; i < EVENTS; i++) {
            expected.push_back(i);
            queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, deadline, [&handled, i]() {
                handled.push_back(i);
            });
            queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, Deadline::after(now, std::chrono::milliseconds(20 + i % 3)), []() {});
        }
        queue.pushEventWithDeadline<QuitEvent>(ServiceIdType{0}, 1min);
        runQueue(queue);

        REQUIRE(handled == expected);
    });
}

TEST_CASE("QueueTests: queues order events of other threads by deadline too") {
    forEveryQueue([](IEventQueue &queue) {
#ifdef TEST_IOURING
        if(queue.get_queue_name_hash() == typeNameHash<v1::Detail::IOUringQueueBase>()) {
            auto version = Ichor::v1::kernelVersion();
            if(!version || *version < Version{.major=5, .minor=18, .patch=0}) {
                return; // pushing events from other threads requires kernel 5.18
            }
        }
#endif
        std::vector<int> handled{};
        std::thread other{};
        queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 1s, [&]() { handled.push_back(3); });
        queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 1ms, [&]() {
            other = std::thread([&]() {
                queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 2s, [&]() { handled.push_back(4); });
                queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 500ms, [&]() { handled.push_back(2); });
                queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 100ms, [&]() { handled.push_back(1); });
                queue.pushEventWithDeadline<QuitEvent>(ServiceIdType{0}, 1min);
            });
            other.join();
        });
        runQueue(queue);

        REQUIRE(handled == std::vector<int>{1, 2, 3, 4});
    });
}

TEST_CASE("QueueTests: coroutines keep the deadline of the event they handle") {
    forEveryQueue([](IEventQueue &queue) {
        std::vector<int> handled{};
        queue.pushEventWithDeadline<RunFunctionEventAsync>(ServiceIdType{0}, 1s, [&]() -> AsyncGenerator<IchorBehaviour> {
            handled.push_back(2);
            // Continues in a new event. That is behind what is due before the event of this coroutine, before what is due after it.
            queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 10ms, [&]() { handled.push_back(3); });
            co_yield {};
            handled.push_back(4);
            co_return {};
        });
        queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 500ms, [&]() { handled.push_back(1); });
        queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 10s, [&]() { handled.push_back(5); });
        queue.pushEventWithDeadline<QuitEvent>(ServiceIdType{0}, 1min);
        runQueue(queue);

        REQUIRE(handled == std::vector<int>{1, 2, 3, 4, 5});
    });
}

namespace Ichor::v1::Detail {
    extern std::atomic<bool> sigintQuit;
    void on_sigint(int sig);
}

namespace {
    Task<int> yieldInTask(std::vector<int> &handled) {
        handled.push_back(2);
        co_await yieldIfUrgent();
        handled.push_back(4);
        co_return 5;
    }
}

namespace {
    struct SlowEvent final : public Event {
        explicit SlowEvent(uint64_t _id, ServiceIdType _originatingService, Deadline _deadline) noexcept : Event(_id, _originatingService, _deadline) {}
        ~SlowEvent() final = default;

        [[nodiscard]] std::string_view get_name() const noexcept final { return NAME; }
        [[nodiscard]] NameHashType get_type() const noexcept final { return TYPE; }

        static constexpr NameHashType TYPE = typeNameHash<SlowEvent>();
        static constexpr std::string_view NAME = typeName<SlowEvent>();
    };

    struct YieldingHandlerService final : public AdvancedService<YieldingHandlerService> {
        struct Config final {
            std::vector<int> *handled{};
        };
        YieldingHandlerService(DependencyRegister &, Properties props, Config config) : AdvancedService(std::move(props)), _config(config) {}
        ~YieldingHandlerService() final = default;
        Task<tl::expected<void, StartError>> start() final {
            _registration = GetThreadLocalManager().registerEventHandler<SlowEvent>(this, this);
            co_return {};
        }
        Task<void> stop() final {
            _registration.reset();
            co_return;
        }
        AsyncGenerator<IchorBehaviour> handleEvent(SlowEvent const &) {
            _config.handled->push_back(1);
            // Due before the event that is being handled, but after the default deadline
            GetThreadLocalEventQueue().pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 5s, [handled = _config.handled]() { handled->push_back(2); });
            co_yield {};
            _config.handled->push_back(3);
            co_return {};
        }
        Config _config;
        EventHandlerRegistration _registration{};
    };
}

TEST_CASE("QueueTests: event handlers keep the deadline of the event they handle") {
    forEveryQueue([](IEventQueue &queue) {
        std::vector<int> handled{};
        queue.getManager().createServiceManager<YieldingHandlerService>(YieldingHandlerService::Config{.handled = &handled});
        queue.pushEventWithDeadline<SlowEvent>(ServiceIdType{0}, 10s);
        queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 20s, [&]() { handled.push_back(4); });
        queue.pushEventWithDeadline<QuitEvent>(ServiceIdType{0}, 1min);
        runQueue(queue);

        REQUIRE(handled == std::vector<int>{1, 2, 3, 4});
    });
}

namespace {
    /// Its stop() waits for another service
    struct WaitingToStopService final : public AdvancedService<WaitingToStopService> {
        struct Config final {
            AsyncManualResetEvent *evt{};
            std::vector<std::string_view> *stopped{};
        };
        WaitingToStopService(DependencyRegister &, Properties props, Config config) : AdvancedService(std::move(props)), _config(config) {}
        ~WaitingToStopService() final = default;
        Task<void> stop() final {
            co_await *_config.evt;
            _config.stopped->emplace_back("waiting");
            co_return;
        }
        Config _config;
    };

    struct StopsLaterService final : public AdvancedService<StopsLaterService> {
        struct Config final {
            AsyncManualResetEvent *evt{};
            std::vector<std::string_view> *stopped{};
        };
        StopsLaterService(DependencyRegister &, Properties props, Config config) : AdvancedService(std::move(props)), _config(config) {}
        ~StopsLaterService() final = default;
        Task<void> stop() final {
            _config.stopped->emplace_back("later");
            if(_config.evt != nullptr) {
                _config.evt->set();
            }
            co_return;
        }
        Config _config;
    };
}

TEST_CASE("QueueTests: quitting continues when a service waits for one with a later deadline") {
    forEveryQueue([](IEventQueue &queue) {
        AsyncManualResetEvent evt{};
        std::vector<std::string_view> stopped{};
        auto &dm = queue.getManager();
        dm.createServiceManager<WaitingToStopService>(WaitingToStopService::Config{.evt = &evt, .stopped = &stopped});
        dm.createServiceManager<StopsLaterService>(StopsLaterService::Config{.evt = &evt, .stopped = &stopped}, Properties{}, DEFAULT_DEADLINE * 2);
        queue.pushEvent<QuitEvent>(ServiceIdType{0});
        // Fails instead of hanging. There is nothing to handle until then, which shouldn't keep it from quitting either.
        std::atomic<bool> done{};
        std::atomic<bool> gaveUp{};
        std::thread watchdog([&]() {
            auto const start = std::chrono::steady_clock::now();
            while(!done && std::chrono::steady_clock::now() - start < 10s) {
                std::this_thread::sleep_for(1ms);
            }
            if(!done) {
                gaveUp = true;
                queue.pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() { evt.set(); });
            }
        });
        runQueue(queue);
        done = true;
        watchdog.join();

        REQUIRE_FALSE(gaveUp);
        REQUIRE(stopped == std::vector<std::string_view>{"later", "waiting"});
    });
}

TEST_CASE("QueueTests: giving up on services after a signal still stops the others") {
    // Never set nor destroyed, neither is allowed after giving up on the coroutine that waits for it
    static auto *evt = new AsyncManualResetEvent();
    std::vector<std::string_view> stopped{};
    ScopeGuard const reset{[]() noexcept { Ichor::v1::Detail::sigintQuit = false; }};
    auto const check = [&](IEventQueue &queue) {
        stopped.clear();
        auto &dm = queue.getManager();
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<WaitingToStopService>(WaitingToStopService::Config{.evt = evt, .stopped = &stopped});
        dm.createServiceManager<StopsLaterService>(StopsLaterService::Config{.evt = nullptr, .stopped = &stopped}, Properties{}, DEFAULT_DEADLINE * 2);
        queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 1s, []() { Ichor::v1::Detail::sigintQuit = true; });
        runQueue(queue);
        Ichor::v1::Detail::sigintQuit = false;
        REQUIRE(stopped == std::vector<std::string_view>{"later"});
    };
    // Shorter than it takes to ask the ones with a later deadline
    constexpr uint64_t quitTimeoutMs = 50;
    auto const onOwnThread = [](std::function<void()> const &fn) {
        std::thread t([&]() {
            fn();
            Ichor::v1::Detail::_local_dm = nullptr;
        });
        t.join();
    };

    onOwnThread([&]() {
        INFO("CondVarQueue");
        CondVarQueue queue{quitTimeoutMs};
        check(queue);
    });
#ifdef TEST_IOURING
    onOwnThread([&]() {
        INFO("IOUringQueue");
        auto queue = std::make_unique<IOUringQueue>(quitTimeoutMs, 10'000);
        REQUIRE(queue->createEventLoop());
        check(*queue);
    });
#endif
#ifdef ICHOR_USE_SDEVENT
    onOwnThread([&]() {
        INFO("SdeventQueue");
        auto queue = std::make_unique<SdeventQueue>(quitTimeoutMs);
        REQUIRE(queue->createEventLoop() != nullptr);
        check(*queue);
    });
#endif
}

TEST_CASE("QueueTests: yieldIfUrgent only gives way to events with an earlier deadline") {
    forEveryQueue([](IEventQueue &queue) {
#ifdef TEST_IOURING
        // Without this flag the queue has to ask the kernel for completions every now and then, which yieldIfUrgent() gives way to as well
        if(queue.get_queue_name_hash() == typeNameHash<v1::Detail::IOUringQueueBase>() &&
           (static_cast<IIOUringQueue &>(queue).getRing()->flags & IORING_SETUP_TASKRUN_FLAG) == 0) {
            return;
        }
#endif
        std::vector<int> handled{};
        queue.pushEventWithDeadline<RunFunctionEventAsync>(ServiceIdType{0}, 1s, [&]() -> AsyncGenerator<IchorBehaviour> {
            auto const deadline = queue.getCurrentDeadline();
            REQUIRE(deadline.relative == 1s);
            handled.push_back(1);
            // Only something less urgent and something that is just as urgent
            queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 10s, [&]() { handled.push_back(7); });
            queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, deadline, [&]() { handled.push_back(6); });
            REQUIRE(yieldIfUrgent().await_ready());
            co_await yieldIfUrgent();
            REQUIRE(handled == std::vector<int>{1});

            queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 10ms, [&]() { handled.push_back(3); });
            REQUIRE_FALSE(yieldIfUrgent().await_ready());
            // Also from a coroutine that can't co_yield to the event loop
            handled.push_back(co_await yieldInTask(handled));
            REQUIRE(queue.getCurrentDeadline() == deadline);
            co_return {};
        });
        queue.pushEventWithDeadline<QuitEvent>(ServiceIdType{0}, 1min);
        runQueue(queue);

        // 6 has the same deadline and was pushed before the coroutine had to continue, so it goes first
        REQUIRE(handled == std::vector<int>{1, 2, 3, 6, 4, 5, 7});
    });
}

TEST_CASE("QueueTests: yieldIfUrgent gives way to events of other threads") {
    forEveryQueue([](IEventQueue &queue) {
#ifdef TEST_IOURING
        if(queue.get_queue_name_hash() == typeNameHash<v1::Detail::IOUringQueueBase>()) {
            auto version = Ichor::v1::kernelVersion();
            if(!version || *version < Version{.major=5, .minor=18, .patch=0}) {
                return; // pushing events from other threads requires kernel 5.18
            }
        }
#endif
        bool urgentHandled{};
        bool sawUrgent{};
        std::thread other{};
        queue.pushEventWithDeadline<RunFunctionEventAsync>(ServiceIdType{0}, 1min, [&]() -> AsyncGenerator<IchorBehaviour> {
            other = std::thread([&]() {
                std::this_thread::sleep_for(5ms);
                queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 1ms, [&]() { urgentHandled = true; });
            });
            auto const start = std::chrono::steady_clock::now();
            while(!urgentHandled && std::chrono::steady_clock::now() - start < 5s) {
                co_await yieldIfUrgent();
            }
            sawUrgent = urgentHandled;
            other.join();
            queue.pushEvent<QuitEvent>(ServiceIdType{0});
            co_return {};
        });
        runQueue(queue);

        REQUIRE(sawUrgent);
    });
}

TEST_CASE("QueueTests: the CondVarQueue doesn't miss events that are pushed while it goes to sleep") {
    bool const spinlock = GENERATE(false, true);
    CondVarQueue queue{5'000, spinlock};
    Ichor::v1::Detail::_local_dm = nullptr; // This thread doesn't run the queue
    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &queue.getManager();
        queue.start(DoNotCaptureSigInt);
    });

    // Each round waits until everything is handled, so the queue is about to wait for more when the next one starts. A missed event is only
    // handled when the wait times out after 500 ms, which can't happen unnoticed for so many rounds.
    constexpr uint64_t ROUNDS = 5'000;
    std::atomic<uint64_t> handled{};
    std::atomic<uint64_t> round{};
    std::atomic<bool> tooSlow{};
    auto const pusher = [&](uint64_t delay) {
        for(uint64_t i = 1; i <= ROUNDS && !tooSlow; i++) {
            while(round.load(std::memory_order_acquire) < i && !tooSlow) {
                std::this_thread::yield();
            }
            // Try different moments, from before the queue looks for events until after it fell asleep
            auto const until = std::chrono::steady_clock::now() + std::chrono::nanoseconds((i * delay) % 20'000);
            while(std::chrono::steady_clock::now() < until) {}
            queue.pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() { handled.fetch_add(1, std::memory_order_release); });
        }
    };
    std::thread first{pusher, 97};
    std::thread second{pusher, 211};
    std::chrono::steady_clock::duration longest{};
    for(uint64_t i = 1; i <= ROUNDS && !tooSlow; i++) {
        auto const start = std::chrono::steady_clock::now();
        round.store(i, std::memory_order_release);
        while(handled.load(std::memory_order_acquire) < i * 2 && !tooSlow) {
            std::this_thread::yield();
            tooSlow = std::chrono::steady_clock::now() - start > 400ms;
        }
        longest = std::max(longest, std::chrono::steady_clock::now() - start);
    }
    first.join();
    second.join();
    queue.pushEvent<QuitEvent>(ServiceIdType{0});
    t.join();

    INFO("longest round took " << std::chrono::duration_cast<std::chrono::microseconds>(longest).count() << " us");
    REQUIRE_FALSE(tooSlow);
    REQUIRE(handled == ROUNDS * 2);
}

TEST_CASE("QueueTests: queues aren't empty until a pushed event is handled") {
    auto const check = [](IEventQueue &queue) {
        constexpr uint64_t ROUNDS = 20'000;
        // Instead of taking 500 ms for every round if a queue isn't woken up
        auto const giveUpAt = std::chrono::steady_clock::now() + 30s;
        uint64_t rounds{};
        std::atomic<uint64_t> handled{};
        uint64_t emptyTooEarly{};
        uint64_t sizeTooEarly{};
        std::thread pusher([&]() {
            waitForRunning(queue.getManager());
            for(uint64_t i = 1; i <= ROUNDS && std::chrono::steady_clock::now() < giveUpAt; i++) {
                queue.pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() { handled.fetch_add(1, std::memory_order_release); });
                while(handled.load(std::memory_order_acquire) < i) {
                    // The event may be handled in between, so look at handled again after the queue said that it is empty
                    if(queue.empty() && handled.load(std::memory_order_acquire) < i) {
                        emptyTooEarly++;
                    }
                    if(queue.size() == 0 && handled.load(std::memory_order_acquire) < i) {
                        sizeTooEarly++;
                    }
                }
                rounds = i;
            }
            queue.pushEvent<QuitEvent>(ServiceIdType{0});
        });
        runQueue(queue);
        pusher.join();

        REQUIRE(emptyTooEarly == 0);
        REQUIRE(sizeTooEarly == 0);
        // Enough on a machine that is too slow for all of them, but not with 500 ms for each
        REQUIRE(rounds >= 100);
    };

    forEveryQueue(check);

    std::thread t([&]() {
        INFO("CondVarQueue with spinlock");
        CondVarQueue queue{5'000, true};
        Ichor::v1::Detail::_local_dm = &queue.getManager();
        check(queue);
    });
    t.join();
}

#ifdef ICHOR_USE_SDEVENT
TEST_CASE("QueueTests: the SdeventQueue counts the events that aren't handled yet") {
    SdeventQueue queue{};
    Ichor::v1::Detail::_local_dm = &queue.getManager();
    auto *loop = queue.createEventLoop();
    uint64_t sizeWhileHandlingFirst{};
    uint64_t sizeWhileHandlingSecond{};
    REQUIRE(queue.size() == 0);

    queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 10ms, [&]() { sizeWhileHandlingFirst = queue.size(); });
    REQUIRE(queue.size() == 1);
    REQUIRE_FALSE(queue.empty());

    std::thread([&queue, &sizeWhileHandlingSecond]() {
        queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 1min, [&]() { sizeWhileHandlingSecond = queue.size(); });
    }).join();
    REQUIRE(queue.size() == 2);

    // Both events, and moving the second one from the other thread into the loop
    for(int i = 0; i < 100 && sizeWhileHandlingSecond == 0; i++) {
        REQUIRE(sd_event_run(loop, 10'000) >= 0);
    }
    REQUIRE(sizeWhileHandlingFirst == 2);
    REQUIRE(sizeWhileHandlingSecond == 1);
    REQUIRE(queue.size() == 0);
    REQUIRE(queue.empty());
}
#endif

TEST_CASE("QueueTests: yieldIfUrgent lets the event loop quit after a signal") {
    CondVarQueue queue{};
    Ichor::v1::Detail::_local_dm = &queue.getManager();
    ScopeGuard const reset{[]() noexcept {
        Ichor::v1::Detail::sigintQuit = false;
        Ichor::v1::Detail::_local_dm = nullptr;
    }};
    bool yields{};
    queue.pushEventWithDeadline<RunFunctionEventAsync>(ServiceIdType{0}, 1s, [&]() -> AsyncGenerator<IchorBehaviour> {
        REQUIRE(yieldIfUrgent().await_ready());
        Ichor::v1::Detail::sigintQuit = true;
        yields = !yieldIfUrgent().await_ready();
        co_await yieldIfUrgent();
        co_return {};
    });
    queue.start(DoNotCaptureSigInt);
    REQUIRE(yields);
}

#ifdef __linux__
namespace {
    /// Its stop() isn't done right away
    struct SlowlyStoppingService final : public AdvancedService<SlowlyStoppingService> {
        struct Config final {
            std::atomic<bool> *stopped{};
        };
        SlowlyStoppingService(DependencyRegister &, Properties props, Config config) : AdvancedService(std::move(props)), _config(config) {}
        ~SlowlyStoppingService() final = default;
        Task<void> stop() final {
            co_await GetThreadLocalManager().pushEventWithDeadlineAsync<RunFunctionEvent>(getServiceId(), DEFAULT_DEADLINE, false, []() {});
            *_config.stopped = true;
            co_return;
        }
        Config _config;
    };
}

TEST_CASE("QueueTests: SIGINT stops the services of an idle queue and then the queue") {
    ScopeGuard const reset{[]() noexcept { Ichor::v1::Detail::sigintQuit = false; }};

    // One queue after another, each of them has to capture the signal again
    auto const check = [](IEventQueue &queue) {
#ifdef ICHOR_USE_BOOST_BEAST
        // Doesn't give services any time to stop after a signal
        if(queue.get_queue_name_hash() == typeNameHash<BoostAsioQueue>()) {
            return;
        }
#endif
        Ichor::v1::Detail::sigintQuit = false;
        std::atomic<bool> stopped{};
        queue.getManager().createServiceManager<SlowlyStoppingService>(SlowlyStoppingService::Config{.stopped = &stopped});

        auto const queueThread = pthread_self();
        auto const start = std::chrono::steady_clock::now();
        std::thread t([&]() {
            waitForRunning(queue.getManager());
            // Long enough to be waiting for something to happen
            std::this_thread::sleep_for(50ms);
            pthread_kill(queueThread, SIGINT);
        });
        runQueue(queue, CaptureSigInt);
        t.join();

        REQUIRE(stopped);
        // Without having to give up on the services after the 5 seconds they get
        REQUIRE(std::chrono::steady_clock::now() - start < 4s);
    };

    forEveryQueue(check);

#ifdef TEST_IOURING
    // With the default time to wait for completions, so that the signal interrupts that
    std::thread t([&]() {
        INFO("IOUringQueue with default settings");
        auto queue = std::make_unique<IOUringQueue>();
        REQUIRE(queue->createEventLoop());
        Ichor::v1::Detail::_local_dm = &queue->getManager();
        check(*queue);
    });
    t.join();
#endif
}

TEST_CASE("QueueTests: SIGINT is captured until the last queue that does so is destroyed") {
    auto const handler = []() {
        struct sigaction action{};
        REQUIRE(sigaction(SIGINT, nullptr, &action) == 0);
        return action.sa_handler;
    };
    auto *const ofUser = +[](int) {};
    auto *const original = ::signal(SIGINT, ofUser);
    REQUIRE(original != SIG_ERR);
    ScopeGuard const reset{[original]() noexcept { ::signal(SIGINT, original); }};
    auto const runWith = [](IEventQueue &queue, bool captureSigInt) {
        queue.pushEvent<QuitEvent>(ServiceIdType{0});
        runQueue(queue, captureSigInt);
    };

    forEveryQueue([&](IEventQueue &queue) {
        runWith(queue, CaptureSigInt);
        REQUIRE(handler() == Ichor::v1::Detail::on_sigint);
        // Others that end earlier, on a thread of their own
        for(bool const captureSigInt : {CaptureSigInt, DoNotCaptureSigInt}) {
            std::thread([&]() {
                CondVarQueue other{};
                Ichor::v1::Detail::_local_dm = &other.getManager();
                runWith(other, captureSigInt);
                Ichor::v1::Detail::_local_dm = nullptr;
            }).join();
            REQUIRE(handler() == Ichor::v1::Detail::on_sigint);
        }
    });
    // The queues are gone
    REQUIRE(handler() == ofUser);

    forEveryQueue([&](IEventQueue &queue) {
        runWith(queue, DoNotCaptureSigInt);
        REQUIRE(handler() == ofUser);
    });
}
#endif

#ifdef ICHOR_USE_SDEVENT
#if ICHOR_EXCEPTIONS_ENABLED
TEST_CASE("QueueTests: an exception from an event handler stops the SdeventQueue") {
    bool const known = GENERATE(true, false);
    int ret{-1};
    bool running{true};
    uint64_t size{1};
    std::thread t([&]() {
        SdeventQueue queue{};
        auto *loop = queue.createEventLoop();
        Ichor::v1::Detail::_local_dm = &queue.getManager();
        queue.pushEvent<RunFunctionEvent>(ServiceIdType{0}, [known]() {
            if(known) {
                throw std::runtime_error("test");
            }
            throw 1; // NOLINT(bugprone-std-exception-baseclass): something that isn't a std::exception
        });
        queue.start(DoNotCaptureSigInt);
        // Not sd_event_loop(), which wouldn't return if it doesn't stop
        for(int i = 0; i < 100 && sd_event_get_state(loop) != SD_EVENT_FINISHED; i++) {
            ret = sd_event_run(loop, 10'000);
        }
        running = queue.is_running() || sd_event_get_state(loop) != SD_EVENT_FINISHED;
        size = queue.size();
        Ichor::v1::Detail::_local_dm = nullptr;
    });
    t.join();

    REQUIRE(ret >= 0);
    REQUIRE_FALSE(running);
    REQUIRE(size == 0);
}
#endif

TEST_CASE("QueueTests: SdeventQueue handles events while other threads keep pushing") {
    struct State final {
        SdeventQueue queue{};
        uint64_t pushed{};
        uint64_t handled{};
    } state{};
    auto *loop = state.queue.createEventLoop();
    Ichor::v1::Detail::_local_dm = &state.queue.getManager();
    ScopeGuard const reset{[]() noexcept { Ichor::v1::Detail::_local_dm = nullptr; }};
    state.queue.start(DoNotCaptureSigInt);

    // Makes sure that there are new events from another thread in every iteration of the event loop
    sd_event_source *source{};
    REQUIRE(sd_event_add_defer(loop, &source, [](sd_event_source *, void *) { return 0; }, &state) >= 0);
    REQUIRE(sd_event_source_set_enabled(source, SD_EVENT_ON) >= 0);
    REQUIRE(sd_event_source_set_priority(source, SD_EVENT_PRIORITY_IDLE) >= 0);
    REQUIRE(sd_event_source_set_prepare(source, [](sd_event_source *, void *userdata) {
        auto &s = *static_cast<State*>(userdata);
        std::thread([&s]() {
            s.queue.pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&s]() { s.handled++; });
        }).join();
        s.pushed++;
        return 0;
    }) >= 0);

    for(int i = 0; i < 100; i++) {
        REQUIRE(sd_event_run(loop, 0) >= 0);
    }
    sd_event_source_unref(source);

    REQUIRE(state.pushed >= 50);
    REQUIRE(state.handled >= 20);
}

TEST_CASE("QueueTests: other sources of an sd-event loop get their turn while there are always events") {
    std::thread t([]() {
        SdeventQueue queue{};
        auto *loop = queue.createEventLoop();
        Ichor::v1::Detail::_local_dm = &queue.getManager();
        queue.start(DoNotCaptureSigInt);

        struct Counts final {
            int timer{};
            int io{};
            uint64_t events{};
            std::array<int, 2> fds{};
        } counts{};
        REQUIRE(pipe(counts.fds.data()) == 0);
        REQUIRE(write(counts.fds[1], "x", 1) == 1);

        sd_event_source *timer{};
        REQUIRE(sd_event_add_time_relative(loop, &timer, CLOCK_MONOTONIC, 1'000, 1, [](sd_event_source *source, uint64_t, void *userdata) {
            static_cast<Counts*>(userdata)->timer++;
            sd_event_source_set_time_relative(source, 1'000);
            return sd_event_source_set_enabled(source, SD_EVENT_ON);
        }, &counts) >= 0);
        // Always readable, so also has to leave turns for the events
        sd_event_source *io{};
        REQUIRE(sd_event_add_io(loop, &io, counts.fds[0], EPOLLIN, [](sd_event_source *, int, uint32_t, void *userdata) {
            static_cast<Counts*>(userdata)->io++;
            return 0;
        }, &counts) >= 0);

        // There always is an event, until the others had enough turns or don't get any
        auto const start = std::chrono::steady_clock::now();
        std::function<void()> const next = [&]() {
            counts.events++;
            if((counts.timer >= 10 && counts.io >= 10 && counts.events >= 10) || std::chrono::steady_clock::now() - start > 5s) {
                queue.pushEvent<QuitEvent>(ServiceIdType{0});
            } else {
                queue.pushEvent<RunFunctionEvent>(ServiceIdType{0}, next);
            }
        };
        next();
        sd_event_loop(loop);

        sd_event_source_unref(timer);
        sd_event_source_unref(io);
        close(counts.fds[0]);
        close(counts.fds[1]);
        Ichor::v1::Detail::_local_dm = nullptr;
        REQUIRE(counts.timer >= 10);
        REQUIRE(counts.io >= 10);
        REQUIRE(counts.events >= 10);
    });
    t.join();
}
#endif

#ifdef TEST_IOURING
TEST_CASE("QueueTests: yieldIfUrgent submits requests and gives way to their completions") {
    bool const immediate = GENERATE(false, true);
    bool completed{};
    bool sawCompletion{};
    uint64_t iterations{};
    std::thread t([&]() {
        auto queue = std::make_unique<IOUringQueue>(10, 10'000);
        REQUIRE(queue->createEventLoop());
        Ichor::v1::Detail::_local_dm = &queue->getManager();
        __kernel_timespec ts{.tv_sec = 0, .tv_nsec = 5'000'000};
        queue->pushEventWithDeadline<RunFunctionEventAsync>(ServiceIdType{0}, 1min, [&]() -> AsyncGenerator<IchorBehaviour> {
            // Not submitted yet when the loop starts. The second one is what timers do.
            auto *sqe = immediate ? queue->getSqeWithImmediateCallback(ServiceIdType{0}, [&](io_uring_cqe *) {
                queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 1ms, [&]() { completed = true; });
            }) : queue->getSqeWithData(ServiceIdType{0}, RelativeDeadline{1ms}, [&](io_uring_cqe *) { completed = true; });
            io_uring_prep_timeout(sqe, &ts, 0, 0);
            auto const start = std::chrono::steady_clock::now();
            while(!completed && std::chrono::steady_clock::now() - start < 5s) {
                iterations++;
                co_await yieldIfUrgent();
            }
            sawCompletion = completed;
            queue->pushEvent<QuitEvent>(ServiceIdType{0});
            co_return {};
        });
        queue->start(DoNotCaptureSigInt);
        REQUIRE(queue->empty());
    });
    t.join();

    REQUIRE(sawCompletion);
    REQUIRE(iterations > 1);
}

namespace {
    /// Runs test in the first event of an IOUringQueue. The test has to push an event that quits.
    void onIOUringQueue(RelativeDeadline deadline, std::function<void(IOUringQueue &)> const &test) {
        std::thread t([&]() {
            auto queue = std::make_unique<IOUringQueue>(10, 10'000);
            REQUIRE(queue->createEventLoop());
            Ichor::v1::Detail::_local_dm = &queue->getManager();
            queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, deadline, [&]() { test(*queue); });
            queue->start(DoNotCaptureSigInt);
            REQUIRE(queue->empty());
            REQUIRE(queue->size() == 0);
        });
        t.join();
    }
}

TEST_CASE("QueueTests: the IOUringQueue orders completions and events by deadline") {
    std::vector<std::string_view> handled{};
    onIOUringQueue(100ms, [&](IOUringQueue &queue) {
        auto const request = [&](RelativeDeadline deadline, std::string_view name) {
            io_uring_prep_nop(queue.getSqeWithData(ServiceIdType{0}, deadline, [&handled, name](io_uring_cqe *) { handled.push_back(name); }));
        };
        auto const push = [&](RelativeDeadline deadline, std::string_view name) {
            queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, deadline, [&handled, name]() { handled.push_back(name); });
        };

        push(500ms, "event 500ms");
        push(2s, "event 2s");
        request(1s, "request 1s");
        request(NO_DEADLINE, "request without deadline, after quitting");
        request(200ms, "request 200ms");
        request(200ms, "second request 200ms");
        io_uring_prep_nop(queue.getSqeWithImmediateCallback(ServiceIdType{0}, [&](io_uring_cqe *) { handled.emplace_back("immediate"); }));
        // Completed now, but not taken from the ring yet
        queue.submitAndWait(1);
        queue.pushEventWithDeadline<QuitEvent>(ServiceIdType{0}, 1min);
    });

    std::vector<std::string_view> const expected{"immediate", "request 200ms", "second request 200ms", "event 500ms", "request 1s", "event 2s"};
    REQUIRE(handled == expected);
}

TEST_CASE("QueueTests: requests inherit the deadline of what made them") {
    std::vector<std::string_view> handled{};
    onIOUringQueue(20s, [&](IOUringQueue &queue) {
        // Pushed after the event that makes the request, due before and after it
        queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 10s, [&]() { handled.emplace_back("event before"); });
        queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 40s, [&]() { handled.emplace_back("event after"); });
        io_uring_prep_nop(queue.getSqeWithData(ServiceIdType{0}, [&](io_uring_cqe *) {
            handled.emplace_back("request");
            // And so does a request made by a completion
            io_uring_prep_nop(queue.getSqeWithData(ServiceIdType{0}, [&](io_uring_cqe *) { handled.emplace_back("request of request"); }));
            queue.submitAndWait(1);
        }));
        queue.submitAndWait(1);
        queue.pushEventWithDeadline<QuitEvent>(ServiceIdType{0}, 1min);
    });

    std::vector<std::string_view> const expected{"event before", "request", "request of request", "event after"};
    REQUIRE(handled == expected);
}

TEST_CASE("QueueTests: changing the deadline of a request") {
    std::string handled{};
    onIOUringQueue(100ms, [&](IOUringQueue &queue) {
        auto const now = std::chrono::steady_clock::now();
        auto const push = [&](RelativeDeadline deadline, char name) {
            queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, Deadline::after(now, deadline), [&handled, name]() { handled += name; });
        };
        // Completes more than once
        static __kernel_timespec ts{.tv_sec = 0, .tv_nsec = 1'000'000};
        auto *multishot = queue.getSqeWithData(ServiceIdType{0}, 1min, [&](io_uring_cqe *cqe) {
            // In the order that they happened: the last one is the only one without IORING_CQE_F_MORE
            handled += (cqe->flags & IORING_CQE_F_MORE) == IORING_CQE_F_MORE ? 'm' : 'l';
        });
        io_uring_prep_timeout(multishot, &ts, 3, IORING_TIMEOUT_MULTISHOT);
        auto const multishotData = multishot->user_data;
        auto *other = queue.getSqeWithData(ServiceIdType{0}, 1min, [&](io_uring_cqe *) { handled += 'o'; });
        io_uring_prep_nop(other);
        auto *later = queue.getSqeWithData(ServiceIdType{0}, 1s, [&](io_uring_cqe *) { handled += 'L'; });
        io_uring_prep_nop(later);
        // Before it completes
        queue.setRequestDeadline(later->user_data, 40s);
        queue.forceSubmit();

        push(20s, '2');
        push(30s, '3');
        push(50s, '5');
        // The queue takes the completions in between these, but has more urgent things to do
        for(int i = 0; i < 5; i++) {
            queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 1s, []() { std::this_thread::sleep_for(3ms); });
        }
        queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 10s, [&, multishotData]() {
            handled += '1';
            // While its completions already wait
            queue.setRequestDeadline(multishotData, 15s);
        });
        queue.pushEventWithDeadline<QuitEvent>(ServiceIdType{0}, 10min);
    });

    REQUIRE(handled == "1mml23L5o");
}

TEST_CASE("QueueTests: the IOUringQueue releases completions that aren't handled anymore when it stops") {
    constexpr int REQUESTS = 5;
    auto const captured = std::make_shared<int>(0);
    onIOUringQueue(1s, [&](IOUringQueue &queue) {
        for(int i = 0; i < REQUESTS; i++) {
            // Completed before the queue quits, but due after it
            io_uring_prep_nop(queue.getSqeWithData(ServiceIdType{0}, NO_DEADLINE, [captured](io_uring_cqe *) { (*captured)++; }));
        }
        queue.submitAndWait(REQUESTS);
        queue.pushEvent<QuitEvent>(ServiceIdType{0});
        // As are these events
        queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, NO_DEADLINE, [captured]() { (*captured)++; });
    });

    REQUIRE(*captured == 0);
    REQUIRE(captured.use_count() == 1);
}

TEST_CASE("QueueTests: the IOUringQueue asks a ring that doesn't show it for completions") {
    // Only makes completions available in io_uring_enter(), without IORING_SETUP_TASKRUN_FLAG to show that there are any
    bool created{};
    bool completed{};
    std::thread t([&]() {
        io_uring ring{};
        if(io_uring_queue_init(2048, &ring, IORING_SETUP_SINGLE_ISSUER | IORING_SETUP_DEFER_TASKRUN) < 0) {
            return;
        }
        created = true;
        ScopeGuard const exit{[&ring]() noexcept { io_uring_queue_exit(&ring); }};
        auto queue = std::make_unique<IOUringQueue>(10, 10'000);
        REQUIRE(queue->useEventLoop(&ring));
        Ichor::v1::Detail::_local_dm = &queue->getManager();
        __kernel_timespec ts{.tv_sec = 0, .tv_nsec = 5'000'000};
        io_uring_prep_timeout(queue->getSqeWithData(ServiceIdType{0}, 1ms, [&](io_uring_cqe *) { completed = true; }), &ts, 0, 0);
        // There always is an event, so the queue never waits for a completion
        auto const start = std::chrono::steady_clock::now();
        std::function<void()> const next = [&]() {
            if(completed || std::chrono::steady_clock::now() - start > 5s) {
                queue->pushEvent<QuitEvent>(ServiceIdType{0});
            } else {
                queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, next);
            }
        };
        next();
        queue->start(DoNotCaptureSigInt);
        Ichor::v1::Detail::_local_dm = nullptr;
    });
    t.join();

    if(!created) {
        SKIP("IORING_SETUP_DEFER_TASKRUN requires kernel 6.1");
    }
    REQUIRE(completed);
}

TEST_CASE("QueueTests: an IOUringQueue that stays busy wakes up another one right away") {
    auto version = Ichor::v1::kernelVersion();
    REQUIRE(version);
    if(version < Version{.major=5, .minor=18, .patch=0}) {
        SKIP("pushing events from other threads requires kernel 5.18");
    }
    std::atomic<IOUringQueue*> other{};
    std::atomic<bool> handled{};
    bool handledInTime{};
    std::thread otherThread([&]() {
        // Looks for events by itself after this long, which it starts to wait for just before the first event below
        auto queue = std::make_unique<IOUringQueue>(10, 999'999'999);
        REQUIRE(queue->createEventLoop());
        Ichor::v1::Detail::_local_dm = &queue->getManager();
        other = queue.get();
        queue->start(DoNotCaptureSigInt);
        Ichor::v1::Detail::_local_dm = nullptr;
    });
    while(other == nullptr) {
        std::this_thread::sleep_for(1ms);
    }
    waitForRunning(other.load()->getManager());
    onIOUringQueue(1s, [&](IOUringQueue &queue) {
        // So that the next submit isn't due yet
        io_uring_prep_nop(queue.getSqeWithData(ServiceIdType{0}, 1s, [](io_uring_cqe *) {}));
        queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 2s, [&]() {
            other.load()->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() { handled = true; });
        });
        queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 3s, [&]() {
            auto const start = std::chrono::steady_clock::now();
            while(!handled && std::chrono::steady_clock::now() - start < 700ms) {
                std::this_thread::yield();
            }
            handledInTime = handled;
            other.load()->pushEvent<QuitEvent>(ServiceIdType{0});
        });
        queue.pushEventWithDeadline<QuitEvent>(ServiceIdType{0}, 10s);
    });
    otherThread.join();

    REQUIRE(handledInTime);
}

TEST_CASE("QueueTests: deadlines of completions") {
    auto const now = std::chrono::steady_clock::now();

    auto const inherited = CompletionDeadline::inherit(Deadline::after(now, 10ms));
    REQUIRE(inherited.completedAt(now) == Deadline::after(now, 10ms));
    REQUIRE(inherited.completedAt(now + 10ms) == Deadline::after(now, 10ms));
    // Too late: not more and more urgent
    REQUIRE(inherited.completedAt(now + 1s) == Deadline::after(now + 1s, 10ms));

    REQUIRE(CompletionDeadline::afterCompletion(10ms).completedAt(now) == Deadline::after(now, 10ms));
    REQUIRE(CompletionDeadline::afterCompletion(NO_DEADLINE).completedAt(now).at == std::chrono::steady_clock::time_point::max());
}

TEST_CASE("QueueTests: the IOUringQueue handles completions while there are always events to handle") {
    using Clock = std::chrono::steady_clock;
    Clock::time_point submitted{};
    Clock::time_point completed{};
    std::thread t([&]() {
        auto queue = std::make_unique<IOUringQueue>(10, 10'000);
        REQUIRE(queue->createEventLoop());
        Ichor::v1::Detail::_local_dm = &queue->getManager();
        __kernel_timespec ts{.tv_sec = 0, .tv_nsec = 20'000'000};

        std::function<void()> const busy = [&]() {
            if(completed == Clock::time_point{} && Clock::now() - submitted < 5s) {
                queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 0ms, [&]() { busy(); });
                return;
            }
            queue->pushEvent<QuitEvent>(ServiceIdType{0});
        };
        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto *sqe = queue->getSqeWithData(ServiceIdType{0}, [&](io_uring_cqe *) {
                completed = Clock::now();
            });
            io_uring_prep_timeout(sqe, &ts, 0, 0);
            submitted = Clock::now();
            busy();
        });
        queue->start(DoNotCaptureSigInt);
    });
    t.join();

    REQUIRE(completed != Clock::time_point{});
    REQUIRE(completed - submitted >= 20ms);
    // Normally well within a millisecond of it, but the machine can be busy
    REQUIRE(completed - submitted < 1s);
}
#endif

TEST_CASE("QueueTests: deadlines don't overflow") {
    auto const now = std::chrono::steady_clock::now();
    using TimePoint = std::chrono::steady_clock::time_point;

    REQUIRE(Deadline::after(now, 5ms).at == now + 5ms);
    REQUIRE(Deadline::after(now, 5ms).relative == 5ms);
    REQUIRE(Deadline::after(now, NO_DEADLINE).at == TimePoint::max());
    REQUIRE(Deadline::after(now, RelativeDeadline::min()).at < now);
}
