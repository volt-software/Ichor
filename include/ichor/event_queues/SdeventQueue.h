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
        /// \param quitTimeoutMs how long services get to stop after SIGINT, before quitting without waiting for them
        explicit SdeventQueue(uint64_t quitTimeoutMs);
        ~SdeventQueue() final;

        void pushEventInternal(std::unique_ptr<Event> &&event) final;
        void reserveEvents(uint64_t amount) final;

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
        /// Makes the event loop handle the most urgent event, if there is one and it isn't going to already
        void scheduleNextEvent();
        void handleNextEvent();
        /// Moves the events of other threads to _events
        void takeOtherThreadEvents();
        /// Starts quitting after SIGINT, stops waiting for it when that takes too long and keeps quitting going
        void checkQuit();
        [[nodiscard]] bool hasBefore(std::chrono::steady_clock::time_point at) const noexcept final;

        v1::RealtimeMutex _otherThreadEventsMutex{};
        std::vector<std::unique_ptr<Event>> _otherThreadEvents{}; // in the order they were pushed
        std::vector<std::unique_ptr<Event>> _otherThreadEventsTaken{}; // empty in between, to reuse its memory
        std::atomic<bool> _hasOtherThreadEvents{false}; // the eventfd was written to for them, only the first push after taking them does so
        sd_event* _eventQueue{};
        std::atomic<uint64_t> _pendingEvents{}; // pushed by any thread and not done being handled
        std::atomic<bool> _quit{false};
        std::atomic<bool> _initializedSdevent{false};
        int _eventfd{};
        std::thread::id _threadId{};
        sd_event_source *_eventfdSource{};
        sd_event_source *_timerSource{};
        sd_event_source *_eventsSource{}; // only there when an event is going to be handled
        sd_event_source *_quitSource{}; // ends the event loop, once quit() was called
        bool _quitEventSent{false};
        std::chrono::steady_clock::time_point _whenQuitEventWasSent{};
        uint64_t _quitTimeoutMs{5'000};
    };
}
