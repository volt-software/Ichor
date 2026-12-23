#pragma once

#include <ichor/Deadline.h>
#include <ichor/Assert.h>
#include <ichor/coroutines/AsyncGenerator.h>
#include <functional>
#include <chrono>

namespace Ichor::v1 {
    enum class TimerState : uint_fast16_t {
        STOPPED,
        STARTING,
        RUNNING,
        STOPPING
    };

    struct ITimer {

        /// Start timer
        /// \return false if timer could not start (maybe already running or currently stopping/starting), true otherwise
        virtual bool startTimer() = 0;

        /// Start timer
        /// \param fireImmediately Do not wait for given interval for first execution
        /// \return false if timer could not start (maybe already running or currently stopping/starting), true otherwise
        virtual bool startTimer(bool fireImmediately) = 0;

        /// \param cb called when timer is stopped, after which it is safe to destroy. Also gets called if timer already stopping/stopped.
        /// \return false if timer could not stop (maybe already stopped or currently stopping/starting), true otherwise
        virtual bool stopTimer(std::function<void()> cb) = 0;

        [[nodiscard]] virtual TimerState getState() const noexcept = 0;

        /// \param nanoseconds
        virtual void setInterval(uint64_t nanoseconds) noexcept = 0;

        virtual void setDeadline(RelativeDeadline deadline) noexcept = 0;
        [[nodiscard]] virtual RelativeDeadline getDeadline() const noexcept = 0;

        /// \param fireOnce
        virtual void setFireOnce(bool fireOnce) noexcept = 0;
        [[nodiscard]] virtual bool getFireOnce() const noexcept = 0;

        [[nodiscard]] virtual uint64_t getTimerId() const noexcept = 0;

        [[nodiscard]] virtual ServiceIdType getRequestingServiceId() const noexcept = 0;


        /// Sets coroutine based callback, adds some overhead compared to sync version. Executed when timer expires. Terminates program if timer is running.
        /// \param fn callback
        virtual void setCallbackAsync(std::function<AsyncGenerator<IchorBehaviour>()> fn) = 0;

        /// Set sync callback to execute when timer expires. Terminates program if timer is running.
        /// \param fn callback
        virtual void setCallback(std::function<void()> fn) = 0;

        /// \tparam Dur std::chrono type
        /// \param duration
        template <typename Dur>
        void setChronoInterval(Dur duration) noexcept {
            int64_t val = std::chrono::nanoseconds(duration).count();

            ICHOR_ASSERT(val >= 0, "timer {} given a negative interval of {} ns", getTimerId(), val);

            setInterval(static_cast<uint64_t>(val));
        }

    protected:
        ~ITimer() = default;
    };
}

template <>
struct fmt::formatter<Ichor::v1::TimerState> {
    constexpr auto parse(format_parse_context& ctx) {
        return ctx.end();
    }

    template <typename FormatContext>
    auto format(const Ichor::v1::TimerState& change, FormatContext& ctx) const {
        switch(change) {
            case Ichor::v1::TimerState::STOPPED:
                return fmt::format_to(ctx.out(), "STOPPED");
            case Ichor::v1::TimerState::STARTING:
                return fmt::format_to(ctx.out(), "STARTING");
            case Ichor::v1::TimerState::RUNNING:
                return fmt::format_to(ctx.out(), "RUNNING");
            case Ichor::v1::TimerState::STOPPING:
                return fmt::format_to(ctx.out(), "STOPPING");
        }
        return fmt::format_to(ctx.out(), "error, please file a bug in Ichor");
    }
};
