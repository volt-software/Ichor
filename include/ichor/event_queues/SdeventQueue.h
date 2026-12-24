#pragma once

#ifndef ICHOR_USE_SDEVENT
#error "Ichor has not been compiled with sdevent support"
#endif

#include <ichor/stl/RealtimeMutex.h>
#include <ichor/event_queues/ISdeventQueue.h>
#include <systemd/sd-event.h>
#include <atomic>
#include <thread>
#include <memory>
#include <vector>

namespace Ichor {
    class SdeventQueue final : public ISdeventQueue {
    public:
        SdeventQueue();
        explicit SdeventQueue(uint64_t unused);
        ~SdeventQueue() final;

        void pushEventInternal(std::unique_ptr<Event> &&event) final;

        [[nodiscard]] bool empty() const final;
        [[nodiscard]] uint64_t size() const final;
        [[nodiscard]] bool is_running() const noexcept final;
        [[nodiscard]] ICHOR_CONST_FUNC_ATTR NameHashType get_queue_name_hash() const noexcept final;

        [[nodiscard]] sd_event* createEventLoop();
        void useEventLoop(sd_event *loop);

        bool start(bool captureSigInt) final;
        [[nodiscard]] bool shouldQuit() final;
        void quit() final;

        [[nodiscard]] v1::NeverNull<sd_event*> getLoop() noexcept final;

    private:
        void registerEventFd();
        void registerTimer();
        void registerEventsSource();
        /// Makes the event loop handle the most urgent event
        [[nodiscard]] bool hasBefore(std::chrono::steady_clock::time_point at) const noexcept final;
        void enableEventsSource();

        mutable v1::RealtimeMutex _otherThreadEventsMutex{};
        std::vector<std::unique_ptr<Event>> _otherThreadEvents{}; // in the order they were pushed
        sd_event* _eventQueue{};
        std::atomic<uint64_t> _pendingEvents{}; // pushed by any thread and not done being handled
        std::atomic<bool> _quit{false};
        std::atomic<bool> _initializedSdevent{false};
        int _eventfd{};
        std::thread::id _threadId{};
        sd_event_source *_eventfdSource{};
        sd_event_source *_timerSource{};
        sd_event_source *_eventsSource{}; // enabled while there is something in _events
    };
}
