#include "TestService.h"
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/services/logging/LoggerFactory.h>
#include <ichor/services/logging/NullFrameworkLogger.h>
#include <ichor/services/logging/NullLogger.h>
#include <ichor/services/metrics/MemoryUsageFunctions.h>
#include <ichor/ichor-mimalloc.h>
#include <iostream>
#include <string>
#include <thread>
#include <array>
#include "../../examples/common/lyra.hpp"


int main(int argc, char *argv[]) {
#if ICHOR_EXCEPTIONS_ENABLED
    try {
#endif
        std::locale::global(std::locale("en_US.UTF-8"));
#if ICHOR_EXCEPTIONS_ENABLED
    } catch(std::runtime_error const &e) {
        fmt::println("Couldn't set locale to en_US.UTF-8: {}", e.what());
    }
#endif

    bool showHelp{};
    bool singleOnly{};
    bool awaitGenerator{};
    bool stackTraces{};

    auto cli = lyra::help(showHelp)
               | lyra::opt(singleOnly)["-s"]["--single"]("Single core only")
               | lyra::opt(awaitGenerator)["-g"]["--generator"]("co_await a generator that has to wait in every iteration, instead of an event")
               | lyra::opt(stackTraces)["-t"]["--stacktraces"]("Record a stack trace where coroutines suspend (DependencyManager::setCoroutineStackTracesEnabled)");

    auto result = cli.parse( { argc, argv } );
    if (!result) {
        fmt::print("Error in command line: {}\n", result.message());
        return 1;
    }

    if (showHelp) {
        std::cout << cli << "\n";
        return 0;
    }

    std::string mode;
    if(awaitGenerator) {
        mode += " generator await";
    }
    if(stackTraces) {
#ifdef ICHOR_HAVE_STD_STACKTRACE
        mode += " with stack traces";
#else
        mode += " with stack traces (no std::stacktrace support, none recorded)";
#endif
    }

    {
        auto start = std::chrono::steady_clock::now();
        auto queue = std::make_unique<PriorityQueue>();
        auto &dm = queue->getManager();
        dm.createServiceManager<LoggerFactory<NullLogger>, ILoggerFactory>();
        dm.createServiceManager<NullFrameworkLogger, IFrameworkLogger>();
        dm.setCoroutineStackTracesEnabled(stackTraces);
        dm.createServiceManager<TestService>(Properties{{"LogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_WARN)}, {"AwaitGenerator", Ichor::v1::make_any<bool>(awaitGenerator)}});
        queue->start(CaptureSigInt);
        auto end = std::chrono::steady_clock::now();
        fmt::println("{} single threaded{} ran for {:L} µs with {:L} peak memory usage {:L} coroutines/s", argv[0], mode, std::chrono::duration_cast<std::chrono::microseconds>(end - start).count(), getPeakRSS(),
                     std::floor(1'000'000. / static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(end - start).count()) * EVENT_COUNT));
    }

    if(!singleOnly) {
        auto start = std::chrono::steady_clock::now();
        std::array<std::thread, 8> threads{};
        for (uint_fast32_t i = 0, j = 0; i < threads.size(); i++, j += 2) {
            threads[i] = std::thread([awaitGenerator, stackTraces] {
                PriorityQueue q;
                auto &dm = q.getManager();
                dm.createServiceManager<LoggerFactory<NullLogger>, ILoggerFactory>();
                dm.createServiceManager<NullFrameworkLogger, IFrameworkLogger>();
                dm.setCoroutineStackTracesEnabled(stackTraces);
                dm.createServiceManager<TestService>(Properties{{"LogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_WARN)}, {"AwaitGenerator", Ichor::v1::make_any<bool>(awaitGenerator)}});
                q.start(CaptureSigInt);
            });
        }
        for (auto & thread : threads) {
            thread.join();
        }
        auto end = std::chrono::steady_clock::now();
        fmt::println("{} multi threaded{} ran for {:L} µs with {:L} peak memory usage {:L} coroutines/s",
                     argv[0], mode, std::chrono::duration_cast<std::chrono::microseconds>(end - start).count(), getPeakRSS(),
                     std::floor(1'000'000. / static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(end - start).count()) * EVENT_COUNT * 8.));
    }

    return 0;
}
