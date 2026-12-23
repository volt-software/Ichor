#pragma once

#include <ichor/stl/RealtimeReadWriteMutex.h>
#include <ichor/stl/ConditionVariableAny.h>
#include <ichor/event_queues/BaseEventQueue.h>
#include <ichor/ConstevalHash.h>
#include <atomic>

namespace Ichor {
    class DependencyManager;

    class PriorityQueue final : public BaseEventQueue {
    public:
        /// Construct a queue based on a mutex and a condition variable
        /// \param spinlock Spinlock 10ms before going to sleep, improves latency in high workload cases at the expense of CPU usage
        PriorityQueue();
        explicit PriorityQueue(uint64_t quitTimeoutMs, bool spinlock = false);
        PriorityQueue(const PriorityQueue&) = delete;
        PriorityQueue(PriorityQueue&&) = delete;
        PriorityQueue& operator=(const PriorityQueue&) = delete;
        PriorityQueue& operator=(PriorityQueue&&) = delete;
        ~PriorityQueue() final;

        void pushEventInternal(std::unique_ptr<Event> &&event) final;

        [[nodiscard]] bool empty() const noexcept final;
        [[nodiscard]] uint64_t size() const noexcept final;
        [[nodiscard]] bool is_running() const noexcept final;
        [[nodiscard]] ICHOR_CONST_FUNC_ATTR NameHashType get_queue_name_hash() const noexcept final;

        bool start(bool captureSigInt) final;
        [[nodiscard]] bool shouldQuit() final;
        void quit() final;

    private:
        void shouldAddQuitEvent();

        mutable v1::RealtimeReadWriteMutex _eventsMutex{}; // guards _events
        v1::ConditionVariableAny<v1::RealtimeReadWriteMutex> _wakeup{};
        std::atomic<bool> _quit{false};
        std::atomic<bool> _processingEvt{false};
        bool _quitEventSent{false};
        bool _spinlock{false};
        std::chrono::steady_clock::time_point _whenQuitEventWasSent{};
        uint64_t _quitTimeoutMs{5'000};
    };
}
