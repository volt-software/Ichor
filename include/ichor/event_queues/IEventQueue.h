#pragma once

#include <cstdint>
#include <memory>
#include <atomic>
#include <ichor/events/Event.h>
#include <ichor/Concepts.h>
#include <ichor/dependency_management/ILifecycleManager.h>

namespace Ichor {
    class DependencyManager;

    class IEventQueue {
    public:
        virtual ~IEventQueue() = default;

        /// Thread-safe
        /// \return
        [[nodiscard]] virtual bool empty() const = 0;

        /// Thread-safe
        /// \return
        [[nodiscard]] virtual uint64_t size() const = 0;

        /// Thread-safe
        [[nodiscard]] virtual bool is_running() const noexcept = 0;

        /// Thread-safe
        [[nodiscard]] ICHOR_CONST_FUNC_ATTR virtual NameHashType get_queue_name_hash() const noexcept = 0;

        /// Starts the event loop, consumes the current thread until a QuitEvent occurs
        /// \param captureSigInt If true, exit on CTRL+C/SigInt
        /// \return true if started, false if there was a problem
        virtual bool start(bool captureSigInt) = 0;

        /// Get manager associated with this queue.
        /// \return
        virtual DependencyManager& getManager() = 0;

        /// Only on the thread that runs the queue. The deadline of the event (or I/O completion) that is being handled now, DEFAULT_DEADLINE from
        /// now if there is none.
        [[nodiscard]] virtual Deadline getCurrentDeadline() const noexcept = 0;

        /// Only on the thread that runs the queue. Whether something is due before the event that is being handled now, or has to be looked at by
        /// the event loop to know that. Meant for long running handlers, see yieldIfUrgent().
        [[nodiscard]] virtual bool shouldYield() const noexcept = 0;

        /// Thread-safe. Push event into event loop, to be handled within DEFAULT_DEADLINE (100 ms)
        /// \tparam EventT Type of event to push, has to derive from Event
        /// \tparam Args auto-deducible arguments for EventT constructor
        /// \param originatingServiceId service that is pushing the event
        /// \param args arguments for EventT constructor
        /// \return event id (can be used in completion/error handlers)
        template <typename EventT, typename... Args>
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires Derived<EventT, Event>
#endif
        uint64_t pushEvent(ServiceIdType originatingServiceId, Args&&... args) {
            return pushEventWithDeadline<EventT>(originatingServiceId, Deadline::fromNow(DEFAULT_DEADLINE), std::forward<Args>(args)...);
        }

        /// Thread-safe. Push event into event loop, to be handled within the specified time. Events with an earlier deadline are handled first.
        /// \tparam EventT Type of event to push, has to derive from Event
        /// \tparam Args auto-deducible arguments for EventT constructor
        /// \param originatingServiceId service that is pushing the event
        /// \param deadline how long from now the event should be handled, e.g. 5ms
        /// \param args arguments for EventT constructor
        /// \return event id (can be used in completion/error handlers)
        template <typename EventT, typename... Args>
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires Derived<EventT, Event>
#endif
        uint64_t pushEventWithDeadline(ServiceIdType originatingServiceId, RelativeDeadline deadline, Args&&... args) {
            return pushEventWithDeadline<EventT>(originatingServiceId, Deadline::fromNow(deadline), std::forward<Args>(args)...);
        }

        /// Thread-safe. Push event into event loop with the specified absolute deadline, e.g. that of the event that this one is a part of handling
        /// \tparam EventT Type of event to push, has to derive from Event
        /// \tparam Args auto-deducible arguments for EventT constructor
        /// \param originatingServiceId service that is pushing the event
        /// \param deadline when the event should be handled
        /// \param args arguments for EventT constructor
        /// \return event id (can be used in completion/error handlers)
        template <typename EventT, typename... Args>
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires Derived<EventT, Event>
#endif
        uint64_t pushEventWithDeadline(ServiceIdType originatingServiceId, Deadline deadline, Args&&... args) {
            static_assert(EventT::TYPE == typeNameHash<EventT>(), "Event typeNameHash wrong");
            static_assert(EventT::NAME == typeName<EventT>(), "Event typeName wrong");

            uint64_t eventId = getNextEventId();
            pushEventInternal(std::unique_ptr<Event>{new EventT(eventId, originatingServiceId, deadline, std::forward<Args>(args)...)});
            return eventId;
        }

        /// Thread-safe. Get the next event ID for this queue (not a global counter)
        /// \return next event id
        [[nodiscard]] uint64_t getNextEventId() noexcept {
            return _eventIdCounter.fetch_add(1, std::memory_order_relaxed);
        }

    protected:
        friend class DependencyManager;
        [[nodiscard]] virtual bool shouldQuit() = 0;
        virtual void quit() = 0;
        virtual void pushEventInternal(std::unique_ptr<Event> &&event) = 0;

        std::atomic<uint64_t> _eventIdCounter{0};
    };

    /// Get event queue associated with current thread. Terminates program if none available.
    /// \return Event queue
    [[nodiscard]] IEventQueue& GetThreadLocalEventQueue() noexcept;

    inline constexpr bool DoNotCaptureSigInt = false;
    inline constexpr bool CaptureSigInt = true;
}
