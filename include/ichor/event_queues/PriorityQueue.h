#pragma once

#include <ichor/stl/RealtimeReadWriteMutex.h>
#include <ichor/stl/ConditionVariableAny.h>
#include <ichor/stl/SectionalPriorityQueue.h>
#include <ichor/event_queues/BaseEventQueue.h>
#include <ichor/ConstevalHash.h>
#include <atomic>

namespace Ichor {
    class DependencyManager;

    // Lower priorities first, and events with the same priority in the order they were pushed: event ids increase. Without the latter, the order
    // of two events with the same priority depends on what else is in the queue: a QuitEvent pushed after millions of events with the same
    // priority came out after a few dozen of them.
    struct PriorityQueueCompare final {
        [[nodiscard]] bool operator()(const std::unique_ptr<Event>& lhs, const std::unique_ptr<Event>& rhs) const noexcept {
            if(lhs->priority == rhs->priority) {
                return lhs->id > rhs->id;
            }

            return lhs->priority > rhs->priority;
        }
    };

    // The PriorityQueue used to leave the order of events with the same priority unspecified, unlike this one. Both keep it now.
    using OrderedPriorityQueueCompare = PriorityQueueCompare;

    template <typename COMPARE = PriorityQueueCompare>
    class TemplatePriorityQueue final : public BaseEventQueue {
    public:
        /// Construct a std::priority_queue based queue, supporting priorities
        /// \param spinlock Spinlock 10ms before going to sleep, improves latency in high workload cases at the expense of CPU usage
        TemplatePriorityQueue();
        explicit TemplatePriorityQueue(uint64_t quitTimeoutMs, bool spinlock = false);
        TemplatePriorityQueue(const TemplatePriorityQueue&) = delete;
        TemplatePriorityQueue(TemplatePriorityQueue&&) = delete;
        TemplatePriorityQueue& operator=(const TemplatePriorityQueue&) = delete;
        TemplatePriorityQueue& operator=(TemplatePriorityQueue&&) = delete;
        ~TemplatePriorityQueue() final;

        void pushEventInternal(uint64_t priority, std::unique_ptr<Event> &&event) final;

        [[nodiscard]] bool empty() const noexcept final;
        [[nodiscard]] uint64_t size() const noexcept final;
        [[nodiscard]] bool is_running() const noexcept final;
        [[nodiscard]] ICHOR_CONST_FUNC_ATTR NameHashType get_queue_name_hash() const noexcept final;

        bool start(bool captureSigInt) final;
        [[nodiscard]] bool shouldQuit() final;
        void quit() final;

    private:
        void shouldAddQuitEvent();

        v1::SectionalPriorityQueue<std::unique_ptr<Event>, COMPARE> _eventQueue{};
        mutable v1::RealtimeReadWriteMutex _eventQueueMutex{};
        v1::ConditionVariableAny<v1::RealtimeReadWriteMutex> _wakeup{};
        std::atomic<bool> _quit{false};
        std::atomic<bool> _processingEvt{false};
        bool _quitEventSent{false};
        bool _spinlock{false};
        std::chrono::steady_clock::time_point _whenQuitEventWasSent{};
        uint64_t _quitTimeoutMs{5'000};
    };

    using PriorityQueue = TemplatePriorityQueue<PriorityQueueCompare>;
    using OrderedPriorityQueue = PriorityQueue;
}
