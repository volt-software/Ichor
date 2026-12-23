#include <ichor/services/clock/ChronoClock.h>
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/services/logging/LoggerFactory.h>
#include <ichor/services/logging/NullFrameworkLogger.h>
#include <ichor/services/metrics/EventStatisticsService.h>
#include <ichor/services/timer/TimerFactoryFactory.h>
#include <ichor/ichor-mimalloc.h>
#include "UsingStatisticsService.h"

// Some compile time logic to instantiate a regular cout logger or to use the spdlog logger, if Ichor has been compiled with it.
#ifdef ICHOR_USE_SPDLOG
#include <ichor/services/logging/SpdlogLogger.h>
#define LOGGER_TYPE SpdlogLogger
#else
#include <ichor/services/logging/CoutLogger.h>
#define LOGGER_TYPE CoutLogger
#endif

#include <chrono>
#include <iostream>

using namespace Ichor;
using namespace std::string_literals;

struct GlobalEventStatistics {
    uint64_t occ;
    int64_t min;
    int64_t max;
};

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

    auto start = std::chrono::steady_clock::now();
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();

    unordered_map<uint64_t, GlobalEventStatistics> globalEventStatistics;
    unordered_map<uint64_t, std::string_view> eventTypeToNameMapper;
    std::chrono::time_point<std::chrono::steady_clock> startProcessingTimestamp{};
    auto evtInterceptor = dm.registerGlobalEventInterceptor<Event>([&](Event const &evt) -> bool {
        startProcessingTimestamp = std::chrono::steady_clock::now();

        auto evtType = evt.get_type();
        if(!eventTypeToNameMapper.contains(evtType)) {
            eventTypeToNameMapper.emplace(evtType, evt.get_name());
        }

        return AllowOthersHandling;
    }, [&](Event const &evt, bool processed) {
        if(!processed) {
            return;
        }

        auto now = std::chrono::steady_clock::now();
        auto processingTime = now - startProcessingTimestamp;
        auto evtType = evt.get_type();
        auto statistics = globalEventStatistics.find(evtType);

        if(statistics == end(globalEventStatistics)) {
            globalEventStatistics.emplace(evtType, GlobalEventStatistics{.occ=1, .min=std::chrono::duration_cast<std::chrono::nanoseconds>(processingTime).count(), .max=std::chrono::duration_cast<std::chrono::nanoseconds>(processingTime).count()});
        } else {
            if(statistics->second.min > std::chrono::duration_cast<std::chrono::nanoseconds>(processingTime).count()) {
                statistics->second.min = std::chrono::duration_cast<std::chrono::nanoseconds>(processingTime).count();
            }
            if(statistics->second.max < std::chrono::duration_cast<std::chrono::nanoseconds>(processingTime).count()) {
                statistics->second.max = std::chrono::duration_cast<std::chrono::nanoseconds>(processingTime).count();
            }
            statistics->second.occ++;
        }
    });

    Ichor::RelativeDeadline deadlineToEnsureStartingFirst = std::chrono::milliseconds(1);

    dm.createServiceManager<ChronoClock, IClock>(Properties{}, deadlineToEnsureStartingFirst);
#ifdef ICHOR_USE_SPDLOG
    dm.createServiceManager<SpdlogSharedService, ISpdlogSharedService>(Properties{}, deadlineToEnsureStartingFirst);
#endif
    dm.createServiceManager<NullFrameworkLogger, IFrameworkLogger>();
    dm.createServiceManager<LoggerFactory<LOGGER_TYPE>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_INFO)}}, deadlineToEnsureStartingFirst);
    dm.createServiceManager<EventStatisticsService, IEventStatisticsService>(Properties{{"ShowStatisticsOnStop", make_any<bool>(true)}}, deadlineToEnsureStartingFirst);
    dm.createServiceManager<UsingStatisticsService>();
    dm.createServiceManager<TimerFactoryFactory>(Properties{}, deadlineToEnsureStartingFirst);
    queue->start(CaptureSigInt);

    fmt::println("Global Event Statistics:");
    uint64_t total_occ{};
    for(auto &[key, statistics] : globalEventStatistics) {
        fmt::println("Event type {} occurred {:L} times, min/max processing: {:L}/{:L} ns", eventTypeToNameMapper[key], statistics.occ, statistics.min, statistics.max);
        total_occ += statistics.occ;
    }
    fmt::println("total events caught: {}", total_occ);

    auto end = std::chrono::steady_clock::now();
    fmt::print("{} ran for {:L} µs\n", argv[0], std::chrono::duration_cast<std::chrono::microseconds>(end-start).count());

    return 0;
}
