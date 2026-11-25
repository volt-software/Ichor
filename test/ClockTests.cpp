#include "Common.h"
#include <ichor/services/clock/ChronoClock.h>
#include <ichor/services/clock/ManualClock.h>
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <limits>

using namespace std::literals;

namespace {
    struct IClockUser {
        [[nodiscard]] virtual IClock &clock() const = 0;
    protected:
        ~IClockUser() = default;
    };

    struct ClockUser final : public IClockUser, public AdvancedService<ClockUser> {
        ClockUser(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
            reg.registerDependency<IClock>(this, DependencyFlags::REQUIRED);
        }

        [[nodiscard]] IClock &clock() const final {
            // the proxy's operator* gives the pointer
            return **_clock;
        }

        void addDependencyInstance(ScopedServiceProxy<IClock*> clock, IService&) {
            _clock = std::move(clock);
        }

        void removeDependencyInstance(ScopedServiceProxy<IClock*>, IService&) {
            _clock = nullptr;
        }

        ScopedServiceProxy<IClock*> _clock{};
    };

    /// A monotonic clock that counts ticks, e.g. of a hardware timer, as IClock's description suggests
    struct TickClock final : public IClock {
        static constexpr std::chrono::microseconds tickDuration{250};

        [[nodiscard]] std::chrono::steady_clock::time_point steadyNow() const noexcept final {
            return std::chrono::steady_clock::time_point{ticks * tickDuration};
        }

        [[nodiscard]] std::chrono::system_clock::time_point systemNow() const noexcept final {
            return std::chrono::system_clock::time_point{};
        }

        uint64_t ticks{};
    };
}

TEST_CASE("ClockTests: ChronoClock is std::chrono's clocks") {
    ChronoClock clock;
    auto const steadyBefore = std::chrono::steady_clock::now();
    auto const systemBefore = std::chrono::system_clock::now();
    auto const steady = clock.steadyNow();
    auto const system = clock.systemNow();
    auto const steadyAfter = std::chrono::steady_clock::now();
    auto const systemAfter = std::chrono::system_clock::now();

    REQUIRE(steadyBefore <= steady);
    REQUIRE(steady <= steadyAfter);
    // the system clock can be set while this runs, but not by much
    REQUIRE(system > systemBefore - 1min);
    REQUIRE(system < systemAfter + 1min);
}

TEST_CASE("ClockTests: timeoutPassed") {
    auto const since = std::chrono::steady_clock::time_point{1h};

    REQUIRE_FALSE(timeoutPassed(since, since, 0));
    REQUIRE(timeoutPassed(since, since + 1ns, 0));
    REQUIRE_FALSE(timeoutPassed(since, since + 10ms, 10));
    REQUIRE(timeoutPassed(since, since + 10ms + 1ns, 10));

    // Timeouts too large for nanoseconds never pass. since + 10'000'000'000'000 ms overflows: HiredisService gave up after its first
    // connection attempt.
    REQUIRE_FALSE(timeoutPassed(since, since + 1s, 10'000'000'000'000));
    REQUIRE_FALSE(timeoutPassed(since, since + 1s, std::numeric_limits<uint64_t>::max()));
}

TEST_CASE("ClockTests: ManualClock only moves when told to") {
    ManualClock clock;
    REQUIRE(clock.steadyNow() == std::chrono::steady_clock::time_point{});
    REQUIRE(clock.systemNow() == std::chrono::system_clock::time_point{});

    SECTION("advance moves both clocks") {
        clock.advance(1500ms);
        REQUIRE(clock.steadyNow() == std::chrono::steady_clock::time_point{1500ms});
        REQUIRE(clock.systemNow() == std::chrono::system_clock::time_point{1500ms});
        clock.advance(0ns);
        REQUIRE(clock.steadyNow() == std::chrono::steady_clock::time_point{1500ms});
    }

    SECTION("setting the system time doesn't change the steady clock") {
        clock.advance(1s);
        auto const t = std::chrono::system_clock::time_point{std::chrono::sys_days{std::chrono::year{2026} / 11 / 22}};
        clock.setSystemNow(t);
        REQUIRE(clock.systemNow() == t);
        REQUIRE(clock.steadyNow() == std::chrono::steady_clock::time_point{1s});
        // the wall clock can go back
        clock.setSystemNow(t - 24h);
        REQUIRE(clock.systemNow() == t - 24h);
        clock.advance(1s);
        REQUIRE(clock.systemNow() == t - 24h + 1s);
        REQUIRE(clock.steadyNow() == std::chrono::steady_clock::time_point{2s});
    }

    SECTION("the system clock is rounded down to its own resolution") {
        clock.advance(1ns);
        REQUIRE(clock.systemNow() == std::chrono::floor<std::chrono::system_clock::duration>(std::chrono::system_clock::time_point{} + 1ns));
    }

    SECTION("advanced from another thread") {
        std::thread t([&clock]() {
            for(int i = 0; i < 1'000; i++) {
                clock.advance(1ms);
            }
        });
        t.join();
        REQUIRE(clock.steadyNow() == std::chrono::steady_clock::time_point{1s});
        REQUIRE(clock.systemNow() == std::chrono::system_clock::time_point{1s});
    }
}

TEST_CASE("ClockTests: a monotonic tick based clock") {
    TickClock clock;
    IClock const &iclock = clock;
    clock.ticks = 4'000;
    REQUIRE(iclock.steadyNow() == std::chrono::steady_clock::time_point{1s});
    auto const deadline = iclock.steadyNow() + 10ms;
    clock.ticks += 39;
    REQUIRE(iclock.steadyNow() < deadline);
    clock.ticks += 1;
    REQUIRE(iclock.steadyNow() >= deadline);
}

TEST_CASE("ClockTests: services get the clock registered as IClock") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    ServiceIdType clockId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<ClockUser, IClockUser>();
        clockId = dm.createServiceManager<ManualClock, IClock>()->getServiceId();
        queue->start(CaptureSigInt);
    });
    Ichor::v1::Detail::_local_dm = nullptr;

    waitForRunning(dm);
    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        auto users = dm.getStartedServices<IClockUser>();
        REQUIRE(users.size() == 1);
        auto clock = dm.getService<IClock>(clockId);
        REQUIRE(clock);
        static_cast<ManualClock*>(clock->first)->advance(42s);
        REQUIRE(users[0]->clock().steadyNow() == std::chrono::steady_clock::time_point{42s});
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
    REQUIRE_FALSE(dm.isRunning());
}
