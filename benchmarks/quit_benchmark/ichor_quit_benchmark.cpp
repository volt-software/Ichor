#include "QuitServices.h"
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/events/InternalEvents.h>
#include <ichor/services/logging/LoggerFactory.h>
#include <ichor/services/logging/NullLogger.h>
#include <ichor/services/logging/NullFrameworkLogger.h>
#include <ichor/services/metrics/MemoryUsageFunctions.h>
#include <ichor/ichor-mimalloc.h>
#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include "../../examples/common/lyra.hpp"

// Measures how long quitting takes with many services that each have suspended coroutines, and how many StopServiceEvents and
// DependencyOfflineEvents that takes. Ideally that's about one of each per service. Also measures coalesced async pushes with many in flight,
// and starting and quitting many services that each get a logger from a LoggerFactory, or that each select a provider by a property.
// With --check, checks that stopping services and coalesced pushes don't get slower with many unrelated coroutines or events waiting, which
// they would if finding the coroutines of a service or the event to coalesce with were a linear search again. And that starting and quitting
// take time linear in the number of services, which they wouldn't if matching services with their dependencies looked through all of them.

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

    struct StartAndQuit {
        std::chrono::nanoseconds start{};
        std::chrono::nanoseconds quit{};
    };

    enum class Kind {
        FACTORY, // services that each get a logger from a LoggerFactory
        SELECT, // services that each select a provider by a property
    };

    [[nodiscard]] char const *describe(Kind kind) {
        return kind == Kind::FACTORY ? "services with a logger each" : "services selecting a provider each";
    }

    StartAndQuit runStartAndQuit(Kind kind, uint64_t services) {
        QuitBenchmarkState state{.services = services};
        auto start = std::chrono::steady_clock::now();
        {
            auto queue = std::make_unique<PriorityQueue>();
            auto &dm = queue->getManager();
            dm.createServiceManager<NullFrameworkLogger, IFrameworkLogger>();
            if(kind == Kind::FACTORY) {
                dm.createServiceManager<LoggerFactory<NullLogger>, ILoggerFactory>();
                for(uint64_t i = 0; i < services; i++) {
                    dm.createServiceManager<FactoryUsingService>(stateProperties(state));
                }
            } else {
                auto const provider = [&dm](uint64_t scope) {
                    dm.createServiceManager<ScopedProvider, IScoped>(Properties{{"scope", Ichor::v1::make_any<uint64_t>(scope)}});
                };
                // Half of the providers before the services selecting them, half after
                for(uint64_t i = 0; i < services; i += 2) {
                    provider(i);
                }
                for(uint64_t i = 0; i < services; i++) {
                    auto props = stateProperties(state);
                    props.emplace("Scope", Ichor::v1::make_any<uint64_t>(i));
                    dm.createServiceManager<SelectingService>(std::move(props));
                }
                for(uint64_t i = 1; i < services; i += 2) {
                    provider(i);
                }
            }
            queue->start(CaptureSigInt);
        }
        auto end = std::chrono::steady_clock::now();
        return StartAndQuit{.start = state.measureStart - start, .quit = end - state.measureStart};
    }

    void runFactory(char const *name, uint64_t services) {
        auto const times = runStartAndQuit(Kind::FACTORY, services);
        fmt::println("{} start and quit of {:L} services with a logger each from a LoggerFactory: start took {:L} µs, quit took {:L} µs with {:L} peak memory usage",
                     name, services, std::chrono::duration_cast<std::chrono::microseconds>(times.start).count(),
                     std::chrono::duration_cast<std::chrono::microseconds>(times.quit).count(), getPeakRSS());
    }

    void runSelect(char const *name, uint64_t services) {
        auto const times = runStartAndQuit(Kind::SELECT, services);
        fmt::println("{} start and quit of {:L} services each selecting one of {:L} providers by a property: start took {:L} µs, quit took {:L} µs with {:L} peak memory usage",
                     name, services, services, std::chrono::duration_cast<std::chrono::microseconds>(times.start).count(),
                     std::chrono::duration_cast<std::chrono::microseconds>(times.quit).count(), getPeakRSS());
    }

    /// Starts and quits CHECK_FACTORY_SERVICES and four times as many services, best of three each. Returns whether the time per service of
    /// starting and of quitting at most doubles, or true if this build's timings can't be judged.
    bool checkLinearInServices(char const *name, Kind kind) {
        auto const nsPerService = [](std::chrono::nanoseconds ns, uint64_t services) {
            return static_cast<double>(ns.count()) / static_cast<double>(services);
        };
        std::array<double, 2> startFew{std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
        std::array<double, 2> startMany = startFew;
        for(uint64_t i = 0; i < 3; i++) {
            auto const few = runStartAndQuit(kind, CHECK_FACTORY_SERVICES);
            auto const many = runStartAndQuit(kind, 4 * CHECK_FACTORY_SERVICES);
            startFew[0] = std::min(startFew[0], nsPerService(few.start, CHECK_FACTORY_SERVICES));
            startFew[1] = std::min(startFew[1], nsPerService(few.quit, CHECK_FACTORY_SERVICES));
            startMany[0] = std::min(startMany[0], nsPerService(many.start, 4 * CHECK_FACTORY_SERVICES));
            startMany[1] = std::min(startMany[1], nsPerService(many.quit, 4 * CHECK_FACTORY_SERVICES));
        }
        bool ok = true;
        for(size_t i = 0; i < 2; i++) {
            char const *what = i == 0 ? "start" : "quit";
#ifdef ICHOR_QUIT_BENCHMARK_CHECK_TIMINGS
            bool const linear = startMany[i] <= 2 * startFew[i];
            fmt::println("{} {} of {}: {:.0f} ns per service for {:L}, {:.0f} ns for {:L}: {}", name, what, describe(kind), startFew[i], CHECK_FACTORY_SERVICES,
                         startMany[i], 4 * CHECK_FACTORY_SERVICES, linear ? "ok" : "FAILED, more than twice as slow per service");
            ok = ok && linear;
#else
            fmt::println("{} {} of {}: {:.0f} ns per service for {:L}, {:.0f} ns for {:L} (not judged in this build)", name, what, describe(kind), startFew[i],
                         CHECK_FACTORY_SERVICES, startMany[i], 4 * CHECK_FACTORY_SERVICES);
#endif
        }
        return ok;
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
    bool factoryOnly{};
    bool selectOnly{};
    bool check{};
    uint64_t services{};
    uint64_t coroutines{QUIT_COROUTINES_PER_SERVICE};
    uint64_t iterations{COALESCE_COROUTINES_PER_SERVICE};

    auto cli = lyra::help(showHelp)
               | lyra::opt(quitOnly)["-q"]["--quit"]("Only the quit benchmark")
               | lyra::opt(coalesceOnly)["-c"]["--coalesce"]("Only the coalesced async push benchmark")
               | lyra::opt(factoryOnly)["-f"]["--factory"]("Only the start and quit of services that each get a logger from a LoggerFactory")
               | lyra::opt(selectOnly)["-s"]["--select"]("Only the start and quit of services that each select a provider by a property")
               | lyra::opt(check)["--check"]("Also check that stops and coalesced pushes don't get slower with many unrelated coroutines or events waiting, and that starting and quitting are linear in the number of services, exit code 1 if not")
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

    bool const all = !quitOnly && !coalesceOnly && !factoryOnly && !selectOnly;
    if(all || quitOnly) {
        runQuit(argv[0], services == 0 ? QUIT_SERVICES_COUNT : services, coroutines);
    }
    if(all || coalesceOnly) {
        runCoalesce(argv[0], services == 0 ? COALESCE_SERVICES_COUNT : services, iterations);
    }
    if(all || factoryOnly) {
        runFactory(argv[0], services == 0 ? FACTORY_SERVICES_COUNT : services);
    }
    if(all || selectOnly) {
        runSelect(argv[0], services == 0 ? FACTORY_SERVICES_COUNT : services);
    }

    if(check) {
        bool ok = checkUnaffectedByWaiting(argv[0], "stop and start of a service", [](uint64_t parked) { return runCycles(parked, CHECK_CYCLES); });
        ok = checkUnaffectedByWaiting(argv[0], "coalesced async push", [](uint64_t inFlight) { return runCoalescedPushes(inFlight, CHECK_PUSHES); }) && ok;
        ok = checkLinearInServices(argv[0], Kind::FACTORY) && ok;
        ok = checkLinearInServices(argv[0], Kind::SELECT) && ok;
        if(!ok) {
            return 1;
        }
    }

    return 0;
}
