Use "../quickbuild.sh --nosan --sdevent --examples --spdlog" in a build directory inside of the checked out repository to build and run the tests (everything is included in the script). Default timeout for commands should be 10 minutes.

Ichor is meant for real-time use, so locks shared between threads need priority inheritance:
- Use `Ichor::v1::RealtimeMutex` with `Ichor::v1::ConditionVariable` (`include/ichor/stl`) in `include` and `src`. Don't use `std::mutex`, `std::shared_mutex`, `std::condition_variable(_any)`, spinlocks or read/write locks (including `RealtimeReadWriteMutex`) in new code, and don't replace a `RealtimeMutex` with one of them.
- Never trade priority inheritance for performance. A bounded worst case is more important than throughput: if a lock is slow in a benchmark, reduce the contention or improve `RealtimeMutex` instead.
- See "Real-time" in `README.md` for the reasons and the existing exceptions.
