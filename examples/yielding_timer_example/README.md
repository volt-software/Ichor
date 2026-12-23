# Yielding Timer Example

This example is a more advanced use-case in comparison to the [Timer Example](../timer_example). This demonstrates how to break up long-running tasks to ensure that other, more urgent tasks can still be processed without blocking the queue for the entire time. This is also called cooperative scheduling.

The coroutine of a long task keeps the deadline of the timer event that started it. `co_yield {}` therefore only lets events go first that are due before that, such as those of the urgent timer.
