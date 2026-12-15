#include "QuitServices.h"
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/events/InternalEvents.h>
#include <ichor/services/logging/LoggerFactory.h>
#include <ichor/services/logging/NullLogger.h>
#include <ichor/services/logging/NullFrameworkLogger.h>
#include <ichor/services/metrics/MemoryUsageFunctions.h>
#include <ichor/ichor-mimalloc.h>
#include <algorithm>
#include <iostream>
#include <limits>
#include "../../examples/common/lyra.hpp"

// Measures how long quitting takes with many services that each have suspended coroutines, and how many StopServiceEvents and
// DependencyOfflineEvents that takes. Ideally that's about one of each per service. Also measures coalesced async pushes with many in flight.
// With --check, checks that stopping services and coalesced pushes don't get slower with many unrelated coroutines or events waiting, which
// they would if finding the coroutines of a service or the event to coalesce with were a linear search again.

namespace {
    struct EventCounts {
        uint64_t stops{};
        uint64_t dependencyOfflines{};
    };

    Properties stateProperties(QuitBenchmarkState &state) {
        return Properties{{"State", Ichor::v1::make_unformattable_any<QuitBenchmarkStateRef>(QuitBenchmarkStateRef{&state})}};
    }

    void runQuit(char const *name, uint64_t services, uint64_t coroutinesPerService) {
        QuitBenchmarkState state{.services = services, .coroutinesPerService = coroutinesPerService};
        EventCounts counts{};
        auto start = std::chrono::steady_clock::now();
        {
            auto queue = std::make_unique<PriorityQueue>();
            auto &dm = queue->getManager();
            auto stopInterceptor = dm.registerGlobalEventInterceptor<StopServiceEvent>([&](StopServiceEvent const &) -> bool {
                counts.stops++;
                return AllowOthersHandling;
            }, [](StopServiceEvent const &, bool) {});
            auto offlineInterceptor = dm.registerGlobalEventInterceptor<DependencyOfflineEvent>([&](DependencyOfflineEvent const &) -> bool {
                counts.dependencyOfflines++;
                return AllowOthersHandling;
            }, [](DependencyOfflineEvent const &, bool) {});
            dm.createServiceManager<NullFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<QuitBaseService, IQuitBase>();
            for(uint64_t i = 0; i < services; i++) {
                dm.createServiceManager<QuitWorkerService>(stateProperties(state));
            }
            queue->start(CaptureSigInt);
        }
        auto end = std::chrono::steady_clock::now();
        fmt::println("{} quit {:L} services with {:L} coroutines each: quit took {:L} µs ({:L} µs in total) with {:L} peak memory usage, "
                     "{:L} StopServiceEvents and {:L} DependencyOfflineEvents handled", name, services, coroutinesPerService,
                     std::chrono::duration_cast<std::chrono::microseconds>(end - state.measureStart).count(),
                     std::chrono::duration_cast<std::chrono::microseconds>(end - start).count(), getPeakRSS(), counts.stops, counts.dependencyOfflines);
    }

    void runCoalesce(char const *name, uint64_t services, uint64_t coroutinesPerService) {
        QuitBenchmarkState state{.services = services, .coroutinesPerService = coroutinesPerService};
        auto start = std::chrono::steady_clock::now();
        {
            auto queue = std::make_unique<PriorityQueue>();
            auto &dm = queue->getManager();
            dm.createServiceManager<NullFrameworkLogger, IFrameworkLogger>();
            for(uint64_t i = 0; i < services; i++) {
                dm.createServiceManager<CoalescingService>(stateProperties(state));
            }
            queue->start(CaptureSigInt);
        }
        auto end = std::chrono::steady_clock::now();
        auto const us = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
        fmt::println("{} coalesced async push by {:L} services, {:L} coroutines each, ran for {:L} µs with {:L} peak memory usage {:L} pushes/s", name, services,
                     coroutinesPerService, us, getPeakRSS(), std::floor(1'000'000. / static_cast<double>(us) * static_cast<double>(services * coroutinesPerService)));
    }

    double nanosecondsPer(QuitBenchmarkState const &state, uint64_t count) {
        return static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(state.measureEnd - state.measureStart).count()) / static_cast<double>(count);
    }

    /// Nanoseconds per stop and start of a service, while another service has parked coroutines
    double runCycles(uint64_t parked, uint64_t cycles) {
        // Shared, the CyclingService opens the gate that the coroutines of the ParkingService wait on when it quits
        QuitBenchmarkState state{.coroutinesPerService = parked, .cycles = cycles};
        {
            auto queue = std::make_unique<PriorityQueue>();
            auto &dm = queue->getManager();
            dm.createServiceManager<NullFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<ParkingService<false>>(stateProperties(state));
            dm.createServiceManager<CycledService, ICycledService>();
            dm.createServiceManager<CyclingService>(stateProperties(state));
            queue->start(CaptureSigInt);
        }
        return nanosecondsPer(state, cycles);
    }

    /// Nanoseconds per coalesced async push of a service that has nothing to coalesce with, while another service waits for inFlight events
    double runCoalescedPushes(uint64_t inFlight, uint64_t pushes) {
        QuitBenchmarkState state{.services = pushes, .coroutinesPerService = inFlight};
        {
            auto queue = std::make_unique<PriorityQueue>();
            auto &dm = queue->getManager();
            dm.createServiceManager<NullFrameworkLogger, IFrameworkLogger>();
            dm.createServiceManager<ParkingService<true>>(stateProperties(state));
            for(uint64_t i = 0; i < pushes; i++) {
                dm.createServiceManager<SingleCoalescedPushService>(stateProperties(state));
            }
            queue->start(CaptureSigInt);
        }
        return nanosecondsPer(state, pushes);
    }

    /// Runs fn without and with CHECK_PARKED unrelated coroutines or events waiting, best of three each. Returns whether the latter isn't more
    /// than twice as slow, or true if this build's timings can't be judged.
    template <typename Fn>
    bool checkUnaffectedByWaiting(char const *name, char const *what, Fn &&fn) {
        double without = std::numeric_limits<double>::max();
        double with = std::numeric_limits<double>::max();
        for(uint64_t i = 0; i < 3; i++) {
            without = std::min(without, fn(0));
            with = std::min(with, fn(CHECK_PARKED));
        }
#ifdef ICHOR_QUIT_BENCHMARK_CHECK_TIMINGS
        bool const ok = with <= 2 * without;
        fmt::println("{} {}: {:.0f} ns, {:.0f} ns with {:L} unrelated ones waiting: {}", name, what, without, with, CHECK_PARKED, ok ? "ok" : "FAILED, more than twice as slow");
        return ok;
#else
        fmt::println("{} {}: {:.0f} ns, {:.0f} ns with {:L} unrelated ones waiting (not judged in this build)", name, what, without, with, CHECK_PARKED);
        return true;
#endif
    }
}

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
    bool quitOnly{};
    bool coalesceOnly{};
    bool check{};
    uint64_t services{};
    uint64_t coroutines{QUIT_COROUTINES_PER_SERVICE};
    uint64_t iterations{COALESCE_COROUTINES_PER_SERVICE};

    auto cli = lyra::help(showHelp)
               | lyra::opt(quitOnly)["-q"]["--quit"]("Only the quit benchmark")
               | lyra::opt(coalesceOnly)["-c"]["--coalesce"]("Only the coalesced async push benchmark")
               | lyra::opt(check)["--check"]("Also check that stops and coalesced pushes don't get slower with many unrelated coroutines or events waiting, exit code 1 if they do")
               | lyra::opt(services, "services")["-n"]["--services"]("Number of services (default: depends on the benchmark)")
               | lyra::opt(coroutines, "coroutines")["-k"]["--coroutines"]("Suspended coroutines per service at quit")
               | lyra::opt(iterations, "iterations")["-i"]["--iterations"]("Coroutines per service that each do one coalesced async push");

    auto result = cli.parse( { argc, argv } );
    if (!result) {
        fmt::print("Error in command line: {}\n", result.message());
        return 1;
    }

    if (showHelp) {
        std::cout << cli << "\n";
        return 0;
    }

    if(!coalesceOnly) {
        runQuit(argv[0], services == 0 ? QUIT_SERVICES_COUNT : services, coroutines);
    }
    if(!quitOnly) {
        runCoalesce(argv[0], services == 0 ? COALESCE_SERVICES_COUNT : services, iterations);
    }

    if(check) {
        bool ok = checkUnaffectedByWaiting(argv[0], "stop and start of a service", [](uint64_t parked) { return runCycles(parked, CHECK_CYCLES); });
        ok = checkUnaffectedByWaiting(argv[0], "coalesced async push", [](uint64_t inFlight) { return runCoalescedPushes(inFlight, CHECK_PUSHES); }) && ok;
        if(!ok) {
            return 1;
        }
    }

    return 0;
}
