#pragma once

#include <ichor/stl/RealtimeMutex.h>
#include <ichor/stl/ConditionVariable.h>
#include <ichor/event_queues/BaseEventQueue.h>
#include <ichor/ConstevalHash.h>
#include <atomic>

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

        // Guards _events and _waiting. Needs priority inheritance: a thread with a low priority that is pushing an event must not be able to keep the
        // thread of the queue waiting because of threads with a priority in between.
        mutable v1::RealtimeMutex _eventsMutex{};
        v1::ConditionVariable _wakeup{};
        // Whether the thread of the queue needs a notification to see a new event. Only the first push after it starts waiting gives one.
        bool _waiting{false};
        std::atomic<bool> _quit{false};
        std::atomic<bool> _processingEvt{false};
        bool _quitEventSent{false};
        bool _spinlock{false};
        std::chrono::steady_clock::time_point _whenQuitEventWasSent{};
        uint64_t _quitTimeoutMs{5'000};
    };
}
