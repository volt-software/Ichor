#pragma once

#include <chrono>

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
}
