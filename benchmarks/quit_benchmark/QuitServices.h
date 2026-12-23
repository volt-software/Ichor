#pragma once

#include <chrono>
#include <ichor/DependencyManager.h>
#include <ichor/coroutines/AsyncManualResetEvent.h>
#include <ichor/dependency_management/AdvancedService.h>
#include <ichor/dependency_management/DependencyRegister.h>
#include <ichor/event_queues/IEventQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/services/logging/Logger.h>

// Internal debugging logs every step of starting and stopping a service, keep the output manageable
#if defined(ICHOR_ENABLE_INTERNAL_DEBUGGING)
constexpr uint64_t QUIT_SERVICES_COUNT = 10;
constexpr uint64_t QUIT_COROUTINES_PER_SERVICE = 2;
constexpr uint64_t COALESCE_SERVICES_COUNT = 10;
constexpr uint64_t COALESCE_COROUTINES_PER_SERVICE = 2;
constexpr uint64_t CHECK_CYCLES = 10;
constexpr uint64_t CHECK_PUSHES = 10;
constexpr uint64_t CHECK_PARKED = 10;
constexpr uint64_t FACTORY_SERVICES_COUNT = 10;
constexpr uint64_t CHECK_FACTORY_SERVICES = 10;
#elif defined(ICHOR_BUILDING_DEBUG) && (defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || defined(_GLIBCXX_DEBUG))
constexpr uint64_t QUIT_SERVICES_COUNT = 100;
constexpr uint64_t QUIT_COROUTINES_PER_SERVICE = 10;
constexpr uint64_t COALESCE_SERVICES_COUNT = 1'000;
constexpr uint64_t COALESCE_COROUTINES_PER_SERVICE = 4;
constexpr uint64_t CHECK_CYCLES = 100;
constexpr uint64_t CHECK_PUSHES = 100;
constexpr uint64_t CHECK_PARKED = 100;
constexpr uint64_t FACTORY_SERVICES_COUNT = 100;
constexpr uint64_t CHECK_FACTORY_SERVICES = 50;
#elif defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || defined(ICHOR_BUILDING_DEBUG)
constexpr uint64_t QUIT_SERVICES_COUNT = 500;
constexpr uint64_t QUIT_COROUTINES_PER_SERVICE = 10;
constexpr uint64_t COALESCE_SERVICES_COUNT = 4'000;
constexpr uint64_t COALESCE_COROUTINES_PER_SERVICE = 4;
constexpr uint64_t CHECK_CYCLES = 1'000;
constexpr uint64_t CHECK_PUSHES = 1'000;
constexpr uint64_t CHECK_PARKED = 1'000;
constexpr uint64_t FACTORY_SERVICES_COUNT = 1'000;
constexpr uint64_t CHECK_FACTORY_SERVICES = 250;
#else
constexpr uint64_t QUIT_SERVICES_COUNT = 4'000;
constexpr uint64_t QUIT_COROUTINES_PER_SERVICE = 10;
constexpr uint64_t COALESCE_SERVICES_COUNT = 32'000;
constexpr uint64_t COALESCE_COROUTINES_PER_SERVICE = 4;
constexpr uint64_t CHECK_CYCLES = 20'000;
constexpr uint64_t CHECK_PUSHES = 10'000;
constexpr uint64_t CHECK_PARKED = 20'000;
constexpr uint64_t FACTORY_SERVICES_COUNT = 10'000;
constexpr uint64_t CHECK_FACTORY_SERVICES = 2'500;
// Only an optimized build without sanitizers or internal debugging has timings that the checks can judge
#define ICHOR_QUIT_BENCHMARK_CHECK_TIMINGS
#endif

using namespace Ichor;
using namespace Ichor::v1;

/// Shared by the services of one queue, the benchmark runs one queue at a time
struct QuitBenchmarkState {
    uint64_t services{};
    uint64_t coroutinesPerService{};
    uint64_t cycles{};
    uint64_t started{};
    uint64_t finished{};
    ServiceIdType cycledServiceId{};
    /// Suspended coroutines wait on this until the benchmark is done with them
    AsyncManualResetEvent gate{};
    std::chrono::steady_clock::time_point measureStart{};
    std::chrono::steady_clock::time_point measureEnd{};
};

/// Ichor's any doesn't hold pointers. Passed with make_unformattable_any.
struct QuitBenchmarkStateRef {
    QuitBenchmarkState *state;
};

/// Quits, and releases the coroutines waiting on the gate after everything that the QuitEvent causes with an earlier deadline
inline void quitAndOpenGate(QuitBenchmarkState &state) {
    auto &queue = GetThreadLocalEventQueue();
    queue.pushEvent<QuitEvent>(ServiceIdType{0});
    queue.pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, DEFAULT_DEADLINE + std::chrono::milliseconds(20), [&state]() {
        state.gate.set();
    });
}

/// Requests a logger, which a LoggerFactory creates for it alone. The last one to start quits, after which their loggers get removed.
class FactoryUsingService final : public AdvancedService<FactoryUsingService> {
public:
    FactoryUsingService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)), _state(Ichor::v1::getProperty<QuitBenchmarkStateRef>(getProperties(), "State").state) {
        reg.registerDependency<ILogger>(this, DependencyFlags::REQUIRED);
    }
    ~FactoryUsingService() final = default;

private:
    Task<tl::expected<void, Ichor::StartError>> start() final {
        if(++_state->started == _state->services) {
            _state->measureStart = std::chrono::steady_clock::now();
            GetThreadLocalEventQueue().pushEvent<QuitEvent>(getServiceId());
        }
        co_return {};
    }

    void addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*>, IService &) {
    }

    void removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*>, IService&) {
    }

    friend DependencyRegister;

    QuitBenchmarkState *_state;
};

struct IScoped {
};

/// Provides IScoped with a "scope" label
class ScopedProvider final : public IScoped, public AdvancedService<ScopedProvider> {
public:
    ScopedProvider() = default;
    ~ScopedProvider() final = default;
};

/// Selects the IScoped of its "Scope". The last one to start quits.
class SelectingService final : public AdvancedService<SelectingService> {
public:
    SelectingService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)), _state(Ichor::v1::getProperty<QuitBenchmarkStateRef>(getProperties(), "State").state) {
        reg.registerDependency<IScoped>(this, DependencyFlags::REQUIRED, Select::where("scope", Ichor::v1::getProperty<uint64_t>(getProperties(), "Scope")));
    }
    ~SelectingService() final = default;

private:
    Task<tl::expected<void, Ichor::StartError>> start() final {
        if(++_state->started == _state->services) {
            _state->measureStart = std::chrono::steady_clock::now();
            GetThreadLocalEventQueue().pushEvent<QuitEvent>(getServiceId());
        }
        co_return {};
    }

    void addDependencyInstance(Ichor::ScopedServiceProxy<IScoped*>, IService &) {
    }

    void removeDependencyInstance(Ichor::ScopedServiceProxy<IScoped*>, IService&) {
    }

    friend DependencyRegister;

    QuitBenchmarkState *_state;
};

struct IQuitBase {
};

/// The dependency of every worker, so stopping it makes all workers go offline as well
class QuitBaseService final : public IQuitBase, public AdvancedService<QuitBaseService> {
public:
    QuitBaseService(DependencyRegister &, Properties props) : AdvancedService(std::move(props)) {}
    ~QuitBaseService() final = default;
};

/// Holds coroutinesPerService suspended coroutines when the program quits. The last one to start pushes the QuitEvent, after the coroutines of
/// every worker are suspended, and the coroutines are released after all stops the QuitEvent caused have been handled.
class QuitWorkerService final : public AdvancedService<QuitWorkerService> {
public:
    QuitWorkerService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)), _state(Ichor::v1::getProperty<QuitBenchmarkStateRef>(getProperties(), "State").state) {
        reg.registerDependency<IQuitBase>(this, DependencyFlags::REQUIRED);
    }
    ~QuitWorkerService() final = default;

private:
    Task<tl::expected<void, Ichor::StartError>> start() final {
        auto &queue = GetThreadLocalEventQueue();
        for(uint64_t i = 0; i < _state->coroutinesPerService; i++) {
            queue.pushEvent<RunFunctionEventAsync>(getServiceId(), [state = _state]() -> AsyncGenerator<IchorBehaviour> {
                co_await state->gate;
                co_return {};
            });
        }

        if(++_state->started == _state->services) {
            // After the RunFunctionEventAsyncs of every worker
            queue.pushEventWithDeadline<RunFunctionEvent>(getServiceId(), DEFAULT_DEADLINE + std::chrono::milliseconds(10), [state = _state]() {
                state->measureStart = std::chrono::steady_clock::now();
                quitAndOpenGate(*state);
            });
        }
        co_return {};
    }

    void addDependencyInstance(Ichor::ScopedServiceProxy<IQuitBase*>, IService &) {
    }

    void removeDependencyInstance(Ichor::ScopedServiceProxy<IQuitBase*>, IService&) {
    }

    friend DependencyRegister;

    QuitBenchmarkState *_state{};
};

/// Starts coroutinesPerService coroutines that each await one coalesced async event, while every other service does the same, so every push
/// looks for the events that all services are still waiting on. The last one to finish quits.
class CoalescingService final : public AdvancedService<CoalescingService> {
public:
    CoalescingService(DependencyRegister &, Properties props) : AdvancedService(std::move(props)), _state(Ichor::v1::getProperty<QuitBenchmarkStateRef>(getProperties(), "State").state) {}
    ~CoalescingService() final = default;

private:
    Task<tl::expected<void, Ichor::StartError>> start() final {
        for(uint64_t i = 0; i < _state->coroutinesPerService; i++) {
            GetThreadLocalEventQueue().pushEvent<RunFunctionEventAsync>(getServiceId(), [this]() -> AsyncGenerator<IchorBehaviour> {
                // After the RunFunctionEventAsyncs of every service
                co_await GetThreadLocalManager().pushEventWithDeadlineAsync<RunFunctionEvent>(getServiceId(), DEFAULT_DEADLINE + std::chrono::milliseconds(10), true, []() {});
                if(++_state->finished == _state->services * _state->coroutinesPerService) {
                    GetThreadLocalEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
                }
                co_return {};
            });
        }
        co_return {};
    }

    QuitBenchmarkState *_state{};
};

/// Has coroutinesPerService coroutines that wait on the gate, or with Awaiting, that each wait for an event that is only handled at the end.
/// Unrelated to what the checks measure, but every linear search through the waiting coroutines or events would go past them.
template <bool Awaiting>
class ParkingService final : public AdvancedService<ParkingService<Awaiting>> {
public:
    ParkingService(DependencyRegister &, Properties props) : AdvancedService<ParkingService<Awaiting>>(std::move(props)), _state(Ichor::v1::getProperty<QuitBenchmarkStateRef>(this->getProperties(), "State").state) {}
    ~ParkingService() final = default;

private:
    Task<tl::expected<void, Ichor::StartError>> start() final {
        for(uint64_t i = 0; i < _state->coroutinesPerService; i++) {
            // Before what the checks measure, which starts at DEFAULT_DEADLINE
            GetThreadLocalEventQueue().pushEventWithDeadline<RunFunctionEventAsync>(this->getServiceId(), DEFAULT_DEADLINE - std::chrono::milliseconds(10), [this]() -> AsyncGenerator<IchorBehaviour> {
                if constexpr (Awaiting) {
                    // After everything else, so it is in flight until the end
                    co_await GetThreadLocalManager().pushEventWithDeadlineAsync<RunFunctionEvent>(this->getServiceId(), DEFAULT_DEADLINE + std::chrono::milliseconds(100), false, []() {});
                } else {
                    co_await _state->gate;
                }
                co_return {};
            });
        }
        co_return {};
    }

    QuitBenchmarkState *_state{};
};

struct ICycledService {
};

/// Stopped and started again by CyclingService
class CycledService final : public ICycledService, public AdvancedService<CycledService> {
public:
    CycledService(DependencyRegister &, Properties props) : AdvancedService(std::move(props)) {}
    ~CycledService() final = default;
};

/// Stops CycledService, which stops this one as well, and starts it again, cycles times. Each stop asks whether the stopped services have
/// coroutines.
class CyclingService final : public AdvancedService<CyclingService> {
public:
    CyclingService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)), _state(Ichor::v1::getProperty<QuitBenchmarkStateRef>(getProperties(), "State").state) {
        reg.registerDependency<ICycledService>(this, DependencyFlags::REQUIRED);
    }
    ~CyclingService() final = default;

private:
    Task<tl::expected<void, Ichor::StartError>> start() final {
        auto &queue = GetThreadLocalEventQueue();
        if(_startCount == 0) {
            // After the coroutines of the ParkingService are suspended
            queue.pushEventWithDeadline<RunFunctionEvent>(getServiceId(), DEFAULT_DEADLINE, [this]() {
                _state->measureStart = std::chrono::steady_clock::now();
                GetThreadLocalEventQueue().pushEventWithDeadline<StopServiceEvent>(getServiceId(), INTERNAL_DEPENDENCY_DEADLINE, _state->cycledServiceId);
            });
        } else if(_startCount < _state->cycles) {
            queue.pushEventWithDeadline<StopServiceEvent>(getServiceId(), INTERNAL_DEPENDENCY_DEADLINE, _state->cycledServiceId);
        } else {
            _state->measureEnd = std::chrono::steady_clock::now();
            quitAndOpenGate(*_state);
        }
        _startCount++;
        co_return {};
    }

    Task<void> stop() final {
        if(_startCount <= _state->cycles) {
            GetThreadLocalEventQueue().pushEvent<StartServiceEvent>(getServiceId(), _state->cycledServiceId);
        }
        co_return;
    }

    void addDependencyInstance(Ichor::ScopedServiceProxy<ICycledService*>, IService &svc) {
        _state->cycledServiceId = svc.getServiceId();
    }

    void removeDependencyInstance(Ichor::ScopedServiceProxy<ICycledService*>, IService&) {
    }

    friend DependencyRegister;

    QuitBenchmarkState *_state{};
    uint64_t _startCount{};
};

/// Awaits one coalesced async event. Each of these services is the first to push one, so each push looks for an earlier one. The last of
/// these services to finish quits.
class SingleCoalescedPushService final : public AdvancedService<SingleCoalescedPushService> {
public:
    SingleCoalescedPushService(DependencyRegister &, Properties props) : AdvancedService(std::move(props)), _state(Ichor::v1::getProperty<QuitBenchmarkStateRef>(getProperties(), "State").state) {}
    ~SingleCoalescedPushService() final = default;

private:
    Task<tl::expected<void, Ichor::StartError>> start() final {
        // After the coroutines of the ParkingService are waiting
        GetThreadLocalEventQueue().pushEvent<RunFunctionEventAsync>(getServiceId(), [this]() -> AsyncGenerator<IchorBehaviour> {
            if(_state->started++ == 0) {
                _state->measureStart = std::chrono::steady_clock::now();
            }
            co_await GetThreadLocalManager().pushEventWithDeadlineAsync<RunFunctionEvent>(getServiceId(), DEFAULT_DEADLINE + std::chrono::milliseconds(10), true, []() {});
            if(++_state->finished == _state->services) {
                _state->measureEnd = std::chrono::steady_clock::now();
                quitAndOpenGate(*_state);
            }
            co_return {};
        });
        co_return {};
    }

    QuitBenchmarkState *_state{};
};
