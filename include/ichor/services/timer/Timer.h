#pragma once

#include <thread>
#include <memory>
#include <ichor/services/timer/ITimer.h>
#include <ichor/event_queues/IEventQueue.h>
#include <ichor/stl/ConditionVariable.h>
#include <ichor/stl/RealtimeMutex.h>

namespace Ichor::v1 {
    template <typename TIMER, typename QUEUE>
    class TimerFactory;

    namespace Detail {
        /// The callbacks given to stopTimer for one run of a Timer, called from an event after the thread stopped.
        struct TimerQuitCallbacks final {
            RealtimeMutex m;
            bool ran{};
            std::vector<std::function<void()>> cbs;
        };
    }

    /// Timer with a thread per running timer, that pushes the callback as an event into the queue on every expiry.
    // NOLINTNEXTLINE(cppcoreguidelines-virtual-class-destructor): final, and ITimer's destructor is protected: nothing deletes it through another type. Also on the forward declaration in TimerFactoryFactory.h.
    class Timer final : public ITimer {
    public:
        ///
        /// \param timerId unique identifier for timer
        /// \param svcId unique identifier for svc using this timer
        Timer(Ichor::ScopedServiceProxy<IEventQueue*> queue, uint64_t timerId, ServiceIdType svcId) noexcept;
        // Not movable: the thread of a running timer references the timer.
        Timer(Timer const &) = delete;
        Timer(Timer &&) = delete;

        ~Timer() noexcept;

        Timer& operator=(Timer const &) = delete;
        Timer& operator=(Timer &&o) = delete;

        /// Thread-safe.
        bool startTimer() final;
        /// Thread-safe.
        bool startTimer(bool fireImmediately) final;
        /// Thread-safe.
        bool stopTimer(std::function<void()> cb) final;

        /// Thread-safe.
        [[nodiscard]] TimerState getState() const noexcept final;

        /// Sets coroutine based callback, adds some overhead compared to sync version. Executed when timer expires. Terminates program if timer is running.
        /// \param fn callback
        void setCallbackAsync(std::function<AsyncGenerator<IchorBehaviour>()> fn) final;

        /// Set sync callback to execute when timer expires. Terminates program if timer is running.
        /// \param fn callback
        void setCallback(std::function<void()> fn) final;
        /// Thread-safe.
        void setInterval(uint64_t nanoseconds) noexcept final;

        /// Thread-safe.
        void setDeadline(RelativeDeadline deadline) noexcept final;
        /// Thread-safe.
        [[nodiscard]] RelativeDeadline getDeadline() const noexcept final;
        /// Thread-safe.
        void setFireOnce(bool fireOnce) noexcept final;
        /// Thread-safe.
        [[nodiscard]] bool getFireOnce() const noexcept final;
        /// Thread-safe.
        [[nodiscard]] uint64_t getTimerId() const noexcept final;

        [[nodiscard]] ServiceIdType getRequestingServiceId() const noexcept final;

    private:

        void insertEventLoop(bool fireImmediately);

        // template <typename TIMER, typename QUEUE>
        // friend class TimerFactory;

        Ichor::ScopedServiceProxy<IEventQueue*> _queue;
        uint64_t _timerId{};
        TimerState _state{};
        bool _fireOnce{};
        uint64_t _intervalNanosec{1'000'000'000};
        std::unique_ptr<std::thread> _eventInsertionThread{};
        std::function<AsyncGenerator<IchorBehaviour>()> _fnAsync{};
        std::shared_ptr<uint64_t> _suspendedRuns{std::make_shared<uint64_t>(0)}; // of _fnAsync, see RunFunctionEventAsync
        std::function<void()> _fn{};
        RelativeDeadline _deadline{DEFAULT_DEADLINE};
        Deadline _lastExpiry{}; // of the last callback that was pushed, the callbacks given to stopTimer go after it
        ServiceIdType _requestingServiceId{};
        std::vector<std::function<void()>> _quitCbs;
        // The callbacks of the last run, until their event ran. Shared with that event, which can run after the timer is destroyed.
        std::shared_ptr<Detail::TimerQuitCallbacks> _pendingQuitCbs;
        mutable RealtimeMutex _m;
        // Wakes up the thread when the timer stops or its interval changes
        ConditionVariable _wakeup;
    };
}
