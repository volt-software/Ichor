#pragma once

#include <chrono>

namespace Ichor {
    /// How soon something should be handled, counting from when it happened: an event was pushed, a timer expired, a connection received something.
    /// std::chrono literals convert to it.
    using RelativeDeadline = std::chrono::steady_clock::duration;

    /// When an event should be handled. All queues handle the event with the earliest deadline first. It only orders events: they are handled as
    /// soon as nothing is more urgent, and are still handled once it has passed.
    struct Deadline final {
        std::chrono::steady_clock::time_point at{};
        /// What `at` was calculated from, for events that are pushed because of this one and should be as urgent
        RelativeDeadline relative{};

        [[nodiscard]] constexpr bool operator==(Deadline const &) const noexcept = default;

        /// Doesn't overflow: NO_DEADLINE stays later than all others
        [[nodiscard]] static constexpr Deadline after(std::chrono::steady_clock::time_point from, RelativeDeadline relative) noexcept {
            constexpr auto latest = std::chrono::steady_clock::time_point::max();
            if(relative > RelativeDeadline::zero() && from > latest - relative) {
                return Deadline{.at = latest, .relative = relative};
            }
            return Deadline{.at = from + relative, .relative = relative};
        }

        [[nodiscard]] static Deadline fromNow(RelativeDeadline relative) noexcept {
            return after(std::chrono::steady_clock::now(), relative);
        }

        /// For deadlines that are known as a point in time, such as the next period of something periodic
        [[nodiscard]] static Deadline atTime(std::chrono::steady_clock::time_point at) noexcept {
            return Deadline{.at = at, .relative = at - std::chrono::steady_clock::now()};
        }
    };

    /// Of events, services, timers and connections that aren't given one
    constexpr RelativeDeadline DEFAULT_DEADLINE = std::chrono::milliseconds(100);
    constexpr RelativeDeadline INTERNAL_DEPENDENCY_DEADLINE = std::chrono::milliseconds(10); // only go below if you know what you're doing
    constexpr RelativeDeadline INTERNAL_INSERT_SERVICE_DEADLINE = std::chrono::milliseconds(5); // only go below if you know what you're doing
    /// Handled when there is nothing with a deadline left, which can be never if the queue is always busy
    constexpr RelativeDeadline NO_DEADLINE = RelativeDeadline::max();
}
