#pragma once

#include <ichor/stl/RealtimeMutex.h>
#include <ichor/stl/ConditionVariable.h>
#include <ichor/event_queues/BaseEventQueue.h>
#include <ichor/ConstevalHash.h>
#include <atomic>
#include <thread>
#include <vector>

namespace Ichor {
    class DependencyManager;

    class CondVarQueue final : public BaseEventQueue {
    public:
        /// Construct a queue based on a mutex and a condition variable
        /// \param spinlock Spinlock 10ms before going to sleep, improves latency in high workload cases at the expense of CPU usage
        CondVarQueue();
        explicit CondVarQueue(uint64_t quitTimeoutMs, bool spinlock = false);
        CondVarQueue(const CondVarQueue&) = delete;
        CondVarQueue(CondVarQueue&&) = delete;
        CondVarQueue& operator=(const CondVarQueue&) = delete;
        CondVarQueue& operator=(CondVarQueue&&) = delete;
        ~CondVarQueue() final;

        void pushEventInternal(std::unique_ptr<Event> &&event) final;
        void reserveEvents(uint64_t amount) final;

        [[nodiscard]] bool empty() const noexcept final;
        [[nodiscard]] uint64_t size() const noexcept final;
        [[nodiscard]] bool is_running() const noexcept final;
        [[nodiscard]] ICHOR_CONST_FUNC_ATTR NameHashType get_queue_name_hash() const noexcept final;

        bool start(bool captureSigInt) final;
        [[nodiscard]] bool shouldQuit() final;
        void quit() final;

    private:
        [[nodiscard]] bool hasBefore(std::chrono::steady_clock::time_point at) const noexcept final;
        void shouldAddQuitEvent();
        /// Moves the events of other threads to _events
        void takeOtherThreadEvents();
        /// Returns when there are events of other threads, or after a while to look at whether the queue should quit
        void waitForOtherThreads();

        // Guards _otherThreadEvents and _waiting. Needs priority inheritance: a thread with a low priority that is pushing an event must not be able to
        // keep the thread of the queue waiting because of threads with a priority in between.
        // The thread of the queue only locks it when there is something to take, and then takes everything at once. If it needed the mutex for every
        // event, threads that keep pushing would get it so often that the queue couldn't keep up.
        v1::RealtimeMutex _otherThreadEventsMutex{};
        std::vector<std::unique_ptr<Event>> _otherThreadEvents{}; // in the order they were pushed
        std::vector<std::unique_ptr<Event>> _otherThreadEventsTaken{}; // empty in between, to reuse its memory
        std::atomic<bool> _hasOtherThreadEvents{false};
        v1::ConditionVariable _wakeup{};
        // Whether the thread of the queue needs a notification to see a new event. Only the first push after it starts waiting gives one.
        bool _waiting{false};
        std::atomic<bool> _quit{false};
        std::atomic<uint64_t> _pendingEvents{}; // pushed by any thread and not done being handled
        std::atomic<std::thread::id> _threadId{}; // that runs the queue and is the only one to use _events, none if it isn't running
        bool _quitEventSent{false};
        bool _spinlock{false};
        std::chrono::steady_clock::time_point _whenQuitEventWasSent{};
        uint64_t _quitTimeoutMs{5'000};
    };
}
