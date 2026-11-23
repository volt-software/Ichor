#pragma once

#include <ichor/Assert.h>
#include <ichor/services/clock/IClock.h>
#include <ichor/dependency_management/AdvancedService.h>
#include <atomic>
#include <cstdint>

namespace Ichor::v1 {
    /// An IClock for tests: time only moves when advance() or setSystemNow() is called, so tests don't have to sleep and can't be
    /// flaky because the machine is busy.
    /// Starts with the steady clock at its epoch and the system clock at the Unix epoch (1970-01-01 00:00:00 UTC).
    /// Can be read and changed from any thread.
    class ManualClock final : public IClock, public AdvancedService<ManualClock> {
    public:
        ManualClock() = default;

        [[nodiscard]] std::chrono::steady_clock::time_point steadyNow() const noexcept final {
            return std::chrono::steady_clock::time_point{std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::nanoseconds{_steadyNs.load(std::memory_order_acquire)})};
        }

        [[nodiscard]] std::chrono::system_clock::time_point systemNow() const noexcept final {
            // floor: with libc++ the system clock counts microseconds
            return std::chrono::system_clock::time_point{std::chrono::floor<std::chrono::system_clock::duration>(std::chrono::nanoseconds{_systemNs.load(std::memory_order_acquire)})};
        }

        /// Moves both clocks forward, like time passing
        void advance(std::chrono::nanoseconds duration) noexcept {
            ICHOR_ASSERT_ALWAYS(duration.count() >= 0, "ManualClock::advance({} ns): the steady clock can't go backwards", duration.count());
            _steadyNs.fetch_add(duration.count(), std::memory_order_acq_rel);
            _systemNs.fetch_add(duration.count(), std::memory_order_acq_rel);
        }

        /// Sets the system clock, like setting the time of a computer. Doesn't change the steady clock.
        void setSystemNow(std::chrono::system_clock::time_point now) noexcept {
            _systemNs.store(std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count(), std::memory_order_release);
        }

    private:
        // Nanoseconds since the epochs. 64 bits of nanoseconds since 1970 last until 2262.
        std::atomic<int64_t> _steadyNs{};
        std::atomic<int64_t> _systemNs{};
    };
}
