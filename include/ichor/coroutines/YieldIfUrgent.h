#pragma once

#include <ichor/event_queues/IEventQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <coroutine>

namespace Ichor {
    /// See yieldIfUrgent()
    class [[nodiscard]] YieldIfUrgentOperation final {
    public:
        explicit YieldIfUrgentOperation(IEventQueue &queue) noexcept : _queue(queue) {
        }

        [[nodiscard]] bool await_ready() const noexcept {
            return !_queue.shouldYield();
        }

        void await_suspend(std::coroutine_handle<> awaiter) const {
            // Not from the service that the coroutine belongs to: events of a service that is gone are skipped, and then nothing resumes it.
            _queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, _queue.getCurrentDeadline(), [awaiter]() { awaiter.resume(); });
        }

        constexpr void await_resume() const noexcept {
        }

    private:
        IEventQueue &_queue;
    };

    /// Gives way to everything that is due before the event that is being handled now, and continues right away if there is nothing like that.
    /// Cheap enough for loops, as long as an iteration does more than a few dozen nanoseconds of work. Works in every coroutine that runs on the
    /// thread of an event queue, including a Task.
    ///
    /// \code
    /// for(auto &chunk : chunks) {
    ///     process(chunk);
    ///     co_await yieldIfUrgent();
    /// }
    /// \endcode
    ///
    /// The coroutine continues with the same deadline. Other events can change things in between, just like with any other co_await.
    [[nodiscard]] inline YieldIfUrgentOperation yieldIfUrgent() {
        return YieldIfUrgentOperation{GetThreadLocalEventQueue()};
    }
}
