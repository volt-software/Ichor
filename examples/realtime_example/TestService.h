#pragma once

#include <ichor/DependencyManager.h>
#include <ichor/services/logging/Logger.h>
#include <ichor/dependency_management/AdvancedService.h>
#include "OptionalService.h"
#include "gsm_enc/gsm_enc.h"
#include <algorithm>
#include <array>
#include <numeric>
#include <ichor/ScopedServiceProxy.h>

using namespace Ichor;

#define ITERATIONS 5'000
#ifdef ICHOR_AARCH64
#define MAXIMUM_DURATION_USEC 1500
#else
#define MAXIMUM_DURATION_USEC 500
#endif

struct ExecuteTaskEvent final : public Event {
    constexpr ExecuteTaskEvent(uint64_t _id, ServiceIdType _originatingService, Deadline _deadline) noexcept : Event(_id, _originatingService, _deadline) {}
    constexpr ~ExecuteTaskEvent() final = default;

    [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr std::string_view get_name() const noexcept final {
        return NAME;
    }
    [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr NameHashType get_type() const noexcept final {
        return TYPE;
    }

    static constexpr NameHashType TYPE = typeNameHash<ExecuteTaskEvent>();
    static constexpr std::string_view NAME = typeName<ExecuteTaskEvent>();
};

class TestService final : public AdvancedService<TestService> {
public:
    TestService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
        reg.registerDependency<ILogger>(this, DependencyFlags::REQUIRED);
        reg.registerDependency<IOptionalService>(this, DependencyFlags::ALLOW_MULTIPLE);
    }
    ~TestService() final = default;

private:
    Task<tl::expected<void, Ichor::StartError>> start() final {
        ICHOR_LOG_INFO(_logger, "TestService started with dependency {}", _injectionCount);
        _started = true;
        _eventHandlerRegistration = GetThreadLocalManager().registerEventHandler<ExecuteTaskEvent>(this, this);
        if(_injectionCount == 2) {
            enqueueWorkload();
        }
        co_return {};
    }

    Task<void> stop() final {
        ICHOR_LOG_INFO(_logger, "TestService stopped with dependency");
        _eventHandlerRegistration.reset();
        co_return;
    }

    void addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService &isvc) {
        _logger = std::move(logger);

        ICHOR_LOG_INFO(_logger, "Inserted logger svcid {} for svcid {}", isvc.getServiceId(), getServiceId());
    }

    void removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*>, IService&) {
        _logger.reset();
    }

    void addDependencyInstance(Ichor::ScopedServiceProxy<IOptionalService*>, IService &isvc) {
        ICHOR_LOG_INFO(_logger, "Inserted IOptionalService svcid {} {}", isvc.getServiceId(), _injectionCount);

        _injectionCount++;
        if(_started && _injectionCount == 2) {
            enqueueWorkload();
        }
    }

    void removeDependencyInstance(Ichor::ScopedServiceProxy<IOptionalService*>, IService&) {
    }

    void enqueueWorkload() {
        GetThreadLocalEventQueue().pushEventWithDeadline<ExecuteTaskEvent>(getServiceId(), std::chrono::milliseconds(1));
    }

    AsyncGenerator<IchorBehaviour> handleEvent(ExecuteTaskEvent const &evt) {
        auto start = std::chrono::high_resolution_clock::now();
        run_gsm_enc_bench(); // run gsm_bench from TACLe bench
        auto endtime = std::chrono::high_resolution_clock::now();
        _executionTimes[_finishedWorkloads++] = std::chrono::duration_cast<std::chrono::microseconds>(endtime - start).count();

        if(_executionTimes[_finishedWorkloads - 1] > MAXIMUM_DURATION_USEC) {
            fmt::print("duration of run {:L} is {:L} µs which exceeded maximum of {:L} µs\n", _finishedWorkloads - 1, _executionTimes[_finishedWorkloads - 1], MAXIMUM_DURATION_USEC);
        }

        if(_finishedWorkloads == ITERATIONS) {
            GetThreadLocalEventQueue().pushEvent<QuitEvent>(getServiceId());

            int64_t min = *std::ranges::min_element(_executionTimes, [](int64_t &a, int64_t &b){return a < b; });
			int64_t max = *std::ranges::max_element(_executionTimes, [](int64_t &a, int64_t &b){return a < b; });
			int64_t avg = std::accumulate(begin(_executionTimes), end(_executionTimes), 0L, [](int64_t i, int64_t &entry){ return i + entry; }) / static_cast<long>(_executionTimes.size());

            fmt::print("duration min/max/avg: {:L}/{:L}/{:L} µs\n", min, max, avg);
        } else {
            GetThreadLocalEventQueue().pushEventWithDeadline<ExecuteTaskEvent>(getServiceId(), std::chrono::milliseconds(1));
        }

        co_return {};
    }

    friend DependencyRegister;
    friend DependencyManager;

    Ichor::ScopedServiceProxy<ILogger*> _logger {};
    bool _started{false};
    size_t _injectionCount{0};
    size_t _finishedWorkloads{0};
    std::array<int64_t, ITERATIONS> _executionTimes{};
    EventHandlerRegistration _eventHandlerRegistration{};
};
