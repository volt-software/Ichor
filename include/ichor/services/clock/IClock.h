#pragma once

#include <chrono>
#include <cstdint>

namespace Ichor::v1 {
    /// Where services get the time from, so that a program decides what time is. Register one implementation as an IClock:
    /// - ChronoClock: std::chrono::steady_clock and std::chrono::system_clock, for normal programs
    /// - ManualClock: time only moves when a test says so
    /// - a clock of your own, e.g. a monotonic clock that counts ticks of a hardware timer: steadyNow() can return
    ///   std::chrono::steady_clock::time_point{ticks * tickDuration}
    ///
    /// The types are std::chrono's, so durations, time_point arithmetic, calendar and formatting all work as usual. Only the time
    /// points of the same IClock can be compared with each other.
    struct IClock {
        /// Monotonic: never goes backwards. For measuring durations and deadlines.
        [[nodiscard]] virtual std::chrono::steady_clock::time_point steadyNow() const noexcept = 0;
        /// Wall clock time since the Unix epoch, can jump either way when the time is set. For dates, e.g. the Date header in HTTP.
        [[nodiscard]] virtual std::chrono::system_clock::time_point systemNow() const noexcept = 0;

    protected:
        ~IClock() = default;
    };

    /// Whether more than timeoutMs milliseconds passed from since to now, two steadyNow()s of the same IClock.
    /// Unlike now > since + std::chrono::milliseconds(timeoutMs), it doesn't overflow for timeouts that are too large for the clock's
    /// nanoseconds (more than about 292 years): those never pass.
    [[nodiscard]] constexpr bool timeoutPassed(std::chrono::steady_clock::time_point since, std::chrono::steady_clock::time_point now, uint64_t timeoutMs) noexcept {
        constexpr auto maxTimeoutMs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::duration::max()).count());
        if(timeoutMs >= maxTimeoutMs) {
            return false;
        }
        return now - since > std::chrono::milliseconds(static_cast<int64_t>(timeoutMs));
    }
}
