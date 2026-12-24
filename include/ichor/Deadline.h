#pragma once

#include <chrono>
// So that a RelativeDeadline can be a property: make_any() requires a formatter
#include <fmt/chrono.h>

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

        /// This one, or the same time as other if that is later. An event pushed with it is handled after an earlier pushed one with deadline other.
        [[nodiscard]] constexpr Deadline notBefore(Deadline const &other) const noexcept {
            return Deadline{.at = at < other.at ? other.at : at, .relative = relative};
        }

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

    /// When the completion of an I/O request should be handled, which isn't known until it completes
    struct CompletionDeadline final {
        /// The same as that of what made the request, as long as it completes before that. Completing later it is due as long after that as the
        /// original was after being pushed: something that waits for I/O over and over shouldn't become more urgent than everything else.
        [[nodiscard]] static constexpr CompletionDeadline inherit(Deadline deadline) noexcept {
            return CompletionDeadline{deadline};
        }

        /// Counting from when it completes
        [[nodiscard]] static constexpr CompletionDeadline afterCompletion(RelativeDeadline relative) noexcept {
            return CompletionDeadline{Deadline{.at = std::chrono::steady_clock::time_point::min(), .relative = relative}};
        }

        /// Never earlier for a later completion, so the completions of requests with the same deadline are handled in the order they completed
        [[nodiscard]] constexpr Deadline completedAt(std::chrono::steady_clock::time_point completed) const noexcept {
            return completed <= requested.at ? requested : Deadline::after(completed, requested.relative);
        }

        Deadline requested{};
    };

    /// Of events, services, timers and connections that aren't given one
    constexpr RelativeDeadline DEFAULT_DEADLINE = std::chrono::milliseconds(100);
    constexpr RelativeDeadline INTERNAL_DEPENDENCY_DEADLINE = std::chrono::milliseconds(10); // only go below if you know what you're doing
    constexpr RelativeDeadline INTERNAL_INSERT_SERVICE_DEADLINE = std::chrono::milliseconds(5); // only go below if you know what you're doing
    /// Handled when there is nothing with a deadline left, which can be never if the queue is always busy
    constexpr RelativeDeadline NO_DEADLINE = RelativeDeadline::max();
}
