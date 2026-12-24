#pragma once

#ifndef ICHOR_USE_LIBURING
#error "Ichor has not been compiled with io_uring support"
#endif

#include <memory>
#include <ichor/services/timer/ITimer.h>
#include <ichor/event_queues/IIOUringQueue.h>
#include <ichor/ichor_liburing.h>
#include <ichor/stl/ReferenceCountedPointer.h>

namespace Ichor::v1 {
    template <typename TIMER, typename QUEUE>
    class TimerFactory;

    // NOLINTNEXTLINE(cppcoreguidelines-virtual-class-destructor): final, and ITimer's destructor is protected: nothing deletes it through another type. Also on the forward declaration in IOUringTimerFactoryFactory.h.
    class IOUringTimer final : public ITimer {
    public:
        ///
        /// \param timerId unique identifier for timer
        /// \param svcId unique identifier for svc using this timer
        IOUringTimer(Ichor::ScopedServiceProxy<IIOUringQueue*> queue, uint64_t timerId, ServiceIdType svcId) noexcept;
        // Not movable: handlers of in-flight requests reference the timer.
        IOUringTimer(IOUringTimer const &) = delete;
        IOUringTimer(IOUringTimer &&) = delete;

        ~IOUringTimer() noexcept;

        IOUringTimer& operator=(IOUringTimer const &) = delete;
        IOUringTimer& operator=(IOUringTimer &&o) = delete;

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
        void armTimeout();
        void submitRemove();
        void submitUpdate();
        void dispatchCallback();
        UringCallback createNewHandler() noexcept;
        UringCallback createNewStopHandler() noexcept;
        UringCallback createNewUpdateHandler() noexcept;
        /// Marks the timer as stopped and pushes an event that calls the callbacks given to stopTimer.
        void finishStopping();

        template <typename TIMER, typename QUEUE>
        friend class TimerFactory;

        Ichor::ScopedServiceProxy<IIOUringQueue*> _q;
        uint64_t _timerId{};
        TimerState _state{};
        bool _fireOnce{};
        // same default as Timer
        __kernel_timespec _timespec{.tv_sec=1, .tv_nsec=0};
        std::function<AsyncGenerator<IchorBehaviour>()> _fnAsync{};
        std::shared_ptr<uint64_t> _suspendedRuns{std::make_shared<uint64_t>(0)}; // of _fnAsync, see RunFunctionEventAsync
        std::function<void()> _fn{};
        RelativeDeadline _deadline{DEFAULT_DEADLINE};
        Deadline _lastExpiry{}; // of the last callback that was pushed, the callbacks given to stopTimer go after it
        ServiceIdType _requestingServiceId{};
        uint64_t _uringTimerId{};
        /// The callbacks given to stopTimer for one run, called from an event
        struct QuitCallbacks final {
            bool ran{};
            std::vector<std::function<void()>> cbs{};
        };
        std::vector<std::function<void()>> _quitCbs;
        // The callbacks of the last run, until their event ran. Shared with that event, which can run after the timer is destroyed.
        std::shared_ptr<QuitCallbacks> _pendingQuitCbs{};
        // Shared with the handlers of in-flight requests, which can outlive the timer. Set when the timer stops, after which
        // it can be destroyed. Every startTimer() creates a new one, so handlers of a previous run never touch the timer.
        ReferenceCountedPointer<bool> _runFinished{make_reference_counted<bool>(true)};

    };
}
