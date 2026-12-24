#pragma once

#include <ichor/stl/RealtimeMutex.h>
#include <chrono>
#include <cstdint>

#if defined(__linux__)
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <atomic>
#include <ctime>
#include <limits>
#define ICHOR_USE_STD_CONDITION_VARIABLE 0
#else
#include <condition_variable>
#define ICHOR_USE_STD_CONDITION_VARIABLE 1
#endif

// Differs from std::condition_variable by working on steady clock only and with every type of mutex, without having a lock of its own.
// The ones of glibc and musl do have one, without priority inheritance. A std::condition_variable_any even has a std::mutex, and waits on the
// system clock with musl.
namespace Ichor::v1 {
#if ICHOR_USE_STD_CONDITION_VARIABLE
    using cv_status = std::cv_status;
    using ConditionVariable = std::condition_variable_any;
#else
    enum class cv_status : uint_fast16_t { no_timeout, timeout };

    namespace Detail {
        template<typename DurT>
        [[nodiscard]] constexpr timespec toTimespec(const std::chrono::time_point<std::chrono::steady_clock, DurT>& atime) noexcept {
            auto s = std::chrono::time_point_cast<std::chrono::seconds>(atime);
            auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(atime - s);

            return timespec{
                .tv_sec=static_cast<std::time_t>(s.time_since_epoch().count()),
                .tv_nsec=static_cast<long>(ns.count())
            };
        }

        /// Converts a relative timeout into an absolute steady_clock deadline, rounding up so that we never wait shorter than requested.
        template<typename RepT, typename PeriodT>
        [[nodiscard]] std::chrono::steady_clock::time_point deadlineFromNow(const std::chrono::duration<RepT, PeriodT>& rtime) noexcept {
            using durT = typename std::chrono::steady_clock::duration;
            auto reltime = std::chrono::duration_cast<durT>(rtime);
            if (reltime < rtime) {
                ++reltime;
            }
            return std::chrono::steady_clock::now() + reltime;
        }

        // The futex that takes a timespec with the size that the libc uses, 32-bit platforms can have both
#if defined(SYS_futex_time64) && defined(SYS_futex)
        inline constexpr long FUTEX_SYSCALL = sizeof(std::time_t) > sizeof(long) ? SYS_futex_time64 : SYS_futex;
#elif defined(SYS_futex_time64)
        inline constexpr long FUTEX_SYSCALL = SYS_futex_time64;
#else
        inline constexpr long FUTEX_SYSCALL = SYS_futex;
#endif
    }

    /// The state that is waited for has to be changed while holding the mutex. notify_all() may be called with or without holding it.
    struct ConditionVariable final {
        explicit ConditionVariable() noexcept = default;
        ~ConditionVariable() noexcept = default;

        // Threads wait on the address of _notifies
        ConditionVariable(const ConditionVariable&) = delete;
        ConditionVariable(ConditionVariable&&) = delete;
        ConditionVariable& operator=(const ConditionVariable&) = delete;
        ConditionVariable& operator=(ConditionVariable&&) = delete;

        void notify_all() noexcept
        {
            _notifies.fetch_add(1);
            ::syscall(Detail::FUTEX_SYSCALL, &_notifies, FUTEX_WAKE_PRIVATE, std::numeric_limits<int>::max(), nullptr, nullptr, 0);
        }

        /// Can return before atime without a notify, like every condition variable.
        template<typename LockT, typename DurationT>
        cv_status wait_until(LockT& lock, const std::chrono::time_point<std::chrono::steady_clock, DurationT>& atime)
        {
            timespec const ts = Detail::toTimespec(atime);

            // Read before unlocking the mutex: a thread that changes the state after this also changes _notifies after this. The kernel only lets
            // this thread sleep if _notifies still has this value, so that notify can't be missed.
            uint32_t const notifies = _notifies.load();
            lock.unlock();
            // Unlike FUTEX_WAIT, this has an absolute timeout. On the monotonic clock, which is the steady clock.
            ::syscall(Detail::FUTEX_SYSCALL, &_notifies, FUTEX_WAIT_BITSET_PRIVATE, notifies, &ts, nullptr, FUTEX_BITSET_MATCH_ANY);
            lock.lock();

            return (std::chrono::steady_clock::now() < atime
                    ? cv_status::no_timeout : cv_status::timeout);
        }

        template<typename LockT, typename RepT, typename PeriodT, typename PredicateT>
        bool wait_for(LockT& lock, const std::chrono::duration<RepT, PeriodT>& rtime, PredicateT pred) {
            // The deadline is computed once, spurious wakeups or notifies must not extend the total waiting time.
            auto const deadline = Detail::deadlineFromNow(rtime);
            while (!pred()) {
                if (wait_until(lock, deadline) == cv_status::timeout) {
                    return pred();
                }
            }
            return true;
        }

    private:
        std::atomic<uint32_t> _notifies{};
        static_assert(sizeof(_notifies) == sizeof(uint32_t) && std::atomic<uint32_t>::is_always_lock_free, "a futex is 32 bits");
    };
#endif
}
