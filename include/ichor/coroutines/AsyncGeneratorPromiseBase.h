///////////////////////////////////////////////////////////////////////////////
// Copyright (c) Lewis Baker
// Licenced under MIT license. See LICENSE.txt for details.
///////////////////////////////////////////////////////////////////////////////

// Copied and modified from Lewis Baker's cppcoro

#pragma once

#include <ichor/Assert.h>
#include <ichor/CoreTypes.h>
#include <ichor/Deadline.h>
#include <coroutine>
#include <cassert>
#include <functional>
#include <memory>
#include <exception>
#include <tl/optional.h>
#include <utility>
#include <ichor/Defines.h>
#include <ichor/Enums.h>
#include <ichor/ConstevalHash.h>
#include <ichor/stl/CompilerSpecific.h>
#ifdef ICHOR_HAVE_STD_STACKTRACE
#include <stacktrace>
#endif

namespace Ichor {
    template<typename T>
    class ICHOR_CORO_AWAIT_ELIDABLE ICHOR_CORO_LIFETIME_BOUND AsyncGenerator;

    class DependencyManager;

    struct Empty;
}

namespace Ichor::v1::Detail {
    constinit thread_local extern DependencyManager *_local_dm;
    /// Whether coroutines on this thread record where they suspend, set by the thread's DependencyManager, see DependencyManager::setCoroutineStackTracesEnabled()
    constinit thread_local extern bool _captureCoroutineStackTraces;

    template<typename T>
    class AsyncGeneratorIterator;
    class AsyncGeneratorYieldOperation;
    template<typename T>
    class AsyncGeneratorAdvanceOperation;

    class AsyncGeneratorPromiseBase {
    public:

        AsyncGeneratorPromiseBase() noexcept
        {
            // 0 has a special meaning. Maybe eventually turn this into an optional?
            // See TaskPromise f.e.
            if(_idCounter == 0) {
                _idCounter = 1;
            }
            // Other variables left intentionally uninitialised as they're
            // only referenced in certain states by which time they should
            // have been initialised.
        }
        virtual ~AsyncGeneratorPromiseBase() = default;

        AsyncGeneratorPromiseBase(const AsyncGeneratorPromiseBase& other) = delete;
        AsyncGeneratorPromiseBase& operator=(const AsyncGeneratorPromiseBase& other) = delete;

        [[nodiscard]] ICHOR_COROUTINE_CONSTEXPR std::suspend_always initial_suspend() const noexcept {
            INTERNAL_COROUTINE_DEBUG("AsyncGeneratorPromiseBase::initial_suspend {} {}", _id, _state);
            return {};
        }

        ICHOR_COROUTINE_CONSTEXPR AsyncGeneratorYieldOperation final_suspend() noexcept;

        /// Exceptions escaping a generator are fatal. Top-level generators are driven by the
        /// DependencyManager, which has no consumer to rethrow to, so storing the exception
        /// would silently swallow it.
        void unhandled_exception() noexcept {
            // Don't bother if we have been cancelled as there is no consumer that will see it.
            ICHOR_ASSERT_ALWAYS(_state == state::cancelled, "an exception escaped generator {}, which is fatal: nothing can rethrow it", _id);
        }

        /// Query if the generator has reached the end of the sequence.
        ///
        /// Only valid to call after resuming from an awaited advance operation.
        /// i.e. Either a begin() or iterator::operator++() operation.
        [[nodiscard]] constexpr virtual bool finished() const noexcept = 0;

        constexpr virtual void set_finished() noexcept = 0;

        /// Request that the generator cancel generation of new items.
        ///
        /// \return
        /// Returns true if the request was completed synchronously and the associated
        /// producer coroutine is now available to be destroyed. In which case the caller
        /// is expected to call destroy() on the coroutine_handle.
        /// Returns false if the producer coroutine was not at a suitable suspend-point.
        /// The coroutine will be destroyed when it next reaches a co_yield or co_return
        /// statement.
        ICHOR_COROUTINE_CONSTEXPR bool request_cancellation() noexcept {
            INTERNAL_COROUTINE_DEBUG("request_cancellation {}", _id);
            const auto previousState = std::exchange(_state, state::cancelled);

            // Not valid to destroy async_generator<T> object if consumer coroutine still suspended
            // in a co_await for next item.
            assert(previousState != state::value_not_ready_consumer_suspended);

            // A coroutine should only ever be cancelled once, from the destructor of the
            // owning async_generator<T> object.
            assert(previousState != state::cancelled);

            return previousState == state::value_ready_producer_suspended;
        }

        [[nodiscard]] constexpr uint64_t get_id() const noexcept {
            return _id;
        }

        [[nodiscard]] constexpr Deadline get_deadline() const noexcept {
            return _deadline;
        }

        /// Also what continuing the coroutine has as deadline: waiting for something doesn't make what it does less urgent
        constexpr void set_deadline(Deadline deadline) noexcept {
            _deadline = deadline;
        }

        [[nodiscard]] ICHOR_CONSTEXPR_VECTOR const ServiceIdType &get_service_id() const noexcept {
            return _svcId;
        }

        ICHOR_CONSTEXPR_VECTOR void set_service_id(ServiceIdType svcId) noexcept {
            _svcId = svcId;
        }

#ifdef ICHOR_HAVE_STD_STACKTRACE
        [[nodiscard]] ICHOR_CONSTEXPR_VECTOR const std::stacktrace &get_stacktrace() const noexcept {
            return _trace;
        }

        ICHOR_CONSTEXPR_VECTOR void set_stacktrace(std::stacktrace &&trace) noexcept {
            _trace = std::move(trace);
        }
#endif

    protected:
        /// Deadline of the event that continues this coroutine. Generators that something other than an event runs don't have one of their own.
        [[nodiscard]] Deadline continuation_deadline() const noexcept {
            return _deadline == Deadline{} ? Deadline::fromNow(INTERNAL_DEPENDENCY_DEADLINE) : _deadline;
        }

        constexpr AsyncGeneratorYieldOperation internal_yield_value() noexcept;
        void terminate_if_on_wrong_thread() const noexcept;

    public:
        friend class AsyncGeneratorYieldOperation;
        template <typename T>
        friend class AsyncGeneratorAdvanceOperation;

        // Ichor forces everything to be on the same thread (or terminates the program)
        // Therefore, we don't need atomic state, like is used in cppcoro
        state _state{state::value_ready_producer_suspended};
        std::coroutine_handle<> _consumerCoroutine;
        uint64_t _id{_idCounter++};
        Deadline _deadline{}; // of what it is run for, see continuation_deadline()
#ifdef ICHOR_HAVE_STD_STACKTRACE
        std::stacktrace _trace;
#endif
        ServiceIdType _svcId{};
#ifdef ICHOR_USE_HARDENING
        DependencyManager *_dmAtTimeOfCreation{_local_dm};
#endif
        tl::optional<bool> _hasSuspended{};

    private:
        static constinit thread_local uint64_t _idCounter;
    };


    class AsyncGeneratorYieldOperation final
    {
    public:

        constexpr AsyncGeneratorYieldOperation(AsyncGeneratorPromiseBase& promise, state initialState) noexcept
                : _promise(promise)
                , _initialState(initialState)
        {
        }

        [[nodiscard]] ICHOR_COROUTINE_CONSTEXPR bool await_ready() const noexcept {
            INTERNAL_COROUTINE_DEBUG("AsyncGeneratorYieldOperation::await_ready {} {}", _initialState, _promise._id);
            return _initialState == state::value_not_ready_consumer_suspended;
        }

        ICHOR_COROUTINE_CONSTEXPR bool await_suspend(std::coroutine_handle<> producer) noexcept;

        constexpr void await_resume() noexcept {
        }

    private:
        AsyncGeneratorPromiseBase& _promise;
        state _initialState;
    };

    template<typename T>
    class AsyncGeneratorPromise final : public AsyncGeneratorPromiseBase
    {
        using value_type = std::remove_reference_t<T>;

    public:
        AsyncGeneratorPromise() noexcept {
            INTERNAL_COROUTINE_DEBUG("AsyncGeneratorPromise<{}>()", typeName<T>());
        }
        // Defined in AsyncGenerator.h, as it needs the complete AsyncGenerator type.
        AsyncGeneratorPromise(const AsyncGeneratorPromise&) = delete;
        AsyncGeneratorPromise(AsyncGeneratorPromise&&) = delete;
        AsyncGeneratorPromise& operator=(const AsyncGeneratorPromise&) = delete;
        AsyncGeneratorPromise& operator=(AsyncGeneratorPromise&&) = delete;
        ~AsyncGeneratorPromise() final;

        ICHOR_COROUTINE_CONSTEXPR AsyncGenerator<T> get_return_object() noexcept {
            return AsyncGenerator<T>{ *this };
        }

        // Yielding and returning push events onto the queue, which may allocate, hence these are not noexcept.
        // Lvalues are copied, use std::move to yield/return move-only types.
        template <typename U = T> requires(!std::is_same_v<U, StartBehaviour> && std::is_copy_constructible_v<U>)
        AsyncGeneratorYieldOperation yield_value(value_type const & value);

        template <typename U = T> requires(!std::is_same_v<U, StartBehaviour>)
        AsyncGeneratorYieldOperation yield_value(value_type&& value);

        void return_value(value_type const &value) requires std::is_copy_constructible_v<T>;

        void return_value(value_type &&value);

        ICHOR_COROUTINE_CONSTEXPR T& value() noexcept {
            INTERNAL_COROUTINE_DEBUG("request value {}, {}", _id, _currentValue.has_value());
            ICHOR_ASSERT_ALWAYS(_currentValue.has_value(), "value() of generator {} that has no value", get_id());
            return *_currentValue;
        }

        [[nodiscard]] constexpr bool finished() const noexcept final {
            return _finished;
        }

        /// The AsyncGenerator owning this coroutine, which is notified when the coroutine is destroyed. nullptr if detached.
        constexpr void set_owner(AsyncGenerator<T> *owner) noexcept {
            _owner = owner;
        }

    private:
        void push_continuable_if_suspended();

        ICHOR_COROUTINE_CONSTEXPR void set_finished() noexcept final {
            INTERNAL_COROUTINE_DEBUG("set_finished {} {}", _id, typeName<T>());

            ICHOR_ASSERT(_currentValue, "generator {} of {} finished without a value", get_id(), typeName<T>());
            _finished = true;
        }

        tl::optional<T> _currentValue{};
        bool _finished{};
        AsyncGenerator<T> *_owner{};
    };

    template<>
    class AsyncGeneratorPromise<void> final : public AsyncGeneratorPromiseBase
    {
    public:
        AsyncGeneratorPromise() noexcept {
            INTERNAL_COROUTINE_DEBUG("AsyncGeneratorPromise<>()");
        }
        // Defined in AsyncGenerator.h, as it needs the complete AsyncGenerator type.
        AsyncGeneratorPromise(const AsyncGeneratorPromise&) = delete;
        AsyncGeneratorPromise(AsyncGeneratorPromise&&) = delete;
        AsyncGeneratorPromise& operator=(const AsyncGeneratorPromise&) = delete;
        AsyncGeneratorPromise& operator=(AsyncGeneratorPromise&&) = delete;
        ~AsyncGeneratorPromise() final;

        ICHOR_COROUTINE_CONSTEXPR AsyncGenerator<void> get_return_object() noexcept;

        AsyncGeneratorYieldOperation yield_value(Ichor::Empty) noexcept;

        void return_void() noexcept;

        [[nodiscard]] constexpr bool finished() const noexcept final {
            return _finished;
        }

        /// The AsyncGenerator owning this coroutine, which is notified when the coroutine is destroyed. nullptr if detached.
        constexpr void set_owner(AsyncGenerator<void> *owner) noexcept {
            _owner = owner;
        }

    private:
        ICHOR_COROUTINE_CONSTEXPR void set_finished() noexcept final {
            INTERNAL_COROUTINE_DEBUG("set_finished {}", _id);
            _finished = true;
        }

        bool _finished{};
        AsyncGenerator<void> *_owner{};
    };
}

#include <ichor/events/ContinuableEvent.h>
