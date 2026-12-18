#include <ichor/Assert.h>
#include <ichor/services/metrics/EventStatisticsService.h>
#include <ichor/DependencyManager.h>
#include <algorithm>
#include <numeric>
#include <ichor/ScopedServiceProxy.h>

namespace {
    Ichor::v1::EventStatisticsConfig configFromProperties(Ichor::Properties const &props) {
        return Ichor::v1::EventStatisticsConfig{
            .showStatisticsOnStop = Ichor::v1::getProperty<bool>(props, "ShowStatisticsOnStop"),
            .averagingInterval = std::chrono::milliseconds(Ichor::v1::getPropertyOr<uint64_t>(props, "AveragingIntervalMs", 500)),
        };
    }
}

Ichor::v1::EventStatisticsService::EventStatisticsService(DependencyRegister &reg, Properties props, Config config) : AdvancedService<EventStatisticsService>(std::move(props)), _config(config) {
    reg.registerDependency<ITimerFactory>(this, DependencyFlags::REQUIRED);
    reg.registerDependency<ILogger>(this, DependencyFlags::REQUIRED);
    reg.registerDependency<IClock>(this, DependencyFlags::REQUIRED);
}

Ichor::v1::EventStatisticsService::EventStatisticsService(DependencyRegister &reg, Properties const &props) : EventStatisticsService(reg, props, configFromProperties(props)) {
}

void Ichor::v1::EventStatisticsService::onConfigChanged(Config config) {
    _config = config;
    if(_timer) {
        _timer->setChronoInterval(_config.averagingInterval);
    }
}

Ichor::Task<tl::expected<void, Ichor::StartError>> Ichor::v1::EventStatisticsService::start() {
    _timer = _timerFactory->createTimer();
    _timer->setChronoInterval(_config.averagingInterval);

    _timer->setCallbackAsync([this]() -> AsyncGenerator<IchorBehaviour> {
        calculateAverage();
        co_return {};
    });

    _interceptorRegistration = GetThreadLocalManager().registerEventInterceptor<Event>(this, this);
    _timer->startTimer();

    // Try to get stopped after all other default priority services, to catch more events. We'll probably still miss services with a lower priority, but alas...
    this->setServicePriority(1'001);

    co_return {};
}

Ichor::Task<void> Ichor::v1::EventStatisticsService::stop() {
    _interceptorRegistration.reset();
    _timer.reset();

    ICHOR_ASSERT_ALWAYS(_logger != nullptr, "EventStatisticsService {} stopping without a logger", getServiceId());

    int64_t total_occ{};

    if(_config.showStatisticsOnStop) {
        // handle last bit of stored statistics by emulating a handleEvent call
        calculateAverage();

        for(auto &[key, statistics] : _averagedStatistics) {
            if(statistics.empty()) {
                continue;
            }

            auto min = std::ranges::min_element(statistics, [](const AveragedStatisticEntry &a, const AveragedStatisticEntry &b){return a.minProcessingTimeRequired < b.minProcessingTimeRequired; })->minProcessingTimeRequired;
            auto max = std::ranges::max_element(statistics, [](const AveragedStatisticEntry &a, const AveragedStatisticEntry &b){return a.maxProcessingTimeRequired < b.maxProcessingTimeRequired; })->maxProcessingTimeRequired;
            auto avg = std::accumulate(begin(statistics), end(statistics), 0L, [](int64_t i, const AveragedStatisticEntry &entry) -> int64_t { return i + entry.avgProcessingTimeRequired; }) / static_cast<int64_t>(statistics.size());
            auto occ = std::accumulate(begin(statistics), end(statistics), 0L, [](int64_t i, const AveragedStatisticEntry &entry){ return i + entry.occurrences; });
            total_occ += occ;

            ICHOR_LOG_ERROR(_logger, "Dm {:L} Event type {} occurred {:L} times, min/max/avg processing: {:L}/{:L}/{:L} ns", GetThreadLocalManager().getId(), _eventTypeToNameMapper[key], occ, min, max, avg);
        }
        ICHOR_LOG_ERROR(_logger, "Dm {:L} total events caught: {}", GetThreadLocalManager().getId(), total_occ);
    }

    co_return;
}

bool Ichor::v1::EventStatisticsService::preInterceptEvent(Event const &evt) {
    _startProcessingTimestamp = _clock->steadyNow();

    auto evtType = evt.get_type();
    if(!_eventTypeToNameMapper.contains(evtType)) {
        _eventTypeToNameMapper.emplace(evtType, evt.get_name());
    }

    return AllowOthersHandling;
}

void Ichor::v1::EventStatisticsService::postInterceptEvent(Event const &evt, bool processed) {
    if(!processed) {
        return;
    }

    auto now = _clock->steadyNow();
    auto processingTime = now - _startProcessingTimestamp;
    auto evtType = evt.get_type();
    auto statistics = _recentEventStatistics.find(evtType);

    if(statistics == end(_recentEventStatistics)) {
        _recentEventStatistics.emplace(evtType, std::vector<StatisticEntry>{{StatisticEntry{
            std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count(),
            std::chrono::duration_cast<std::chrono::nanoseconds>(processingTime).count()}}});
    } else {
        statistics->second.emplace_back(
                std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count(),
                std::chrono::duration_cast<std::chrono::nanoseconds>(processingTime).count());
    }

    if(processingTime > 1ms) {
        fmt::println("LONG EVENT {} {}", evt.get_name(), evt.originatingService);
        if(evt.originatingService != ServiceIdType{0}) {
            auto &dm = GetThreadLocalManager();
            auto svc = dm.getIService(evt.originatingService);
            // originating service may already have been removed, e.g. when quitting
            if(svc) {
                fmt::println("SVC {}", (*svc)->getServiceName());
            }
        }
    }
}

void Ichor::v1::EventStatisticsService::addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService &) {
    _logger = std::move(logger);
}

void Ichor::v1::EventStatisticsService::removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*>, IService &) {
    _logger = nullptr;
}

void Ichor::v1::EventStatisticsService::addDependencyInstance(Ichor::ScopedServiceProxy<ITimerFactory*> factory, IService &) {
    _timerFactory = std::move(factory);
}

void Ichor::v1::EventStatisticsService::removeDependencyInstance(Ichor::ScopedServiceProxy<ITimerFactory*>, IService &) {
    _timerFactory = nullptr;
}

void Ichor::v1::EventStatisticsService::addDependencyInstance(Ichor::ScopedServiceProxy<IClock*> clock, IService &) {
    _clock = std::move(clock);
}

void Ichor::v1::EventStatisticsService::removeDependencyInstance(Ichor::ScopedServiceProxy<IClock*>, IService &) {
    _clock = nullptr;
}

void Ichor::v1::EventStatisticsService::calculateAverage() {
    int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(_clock->steadyNow().time_since_epoch()).count();
    decltype(_recentEventStatistics) newVec{};
    newVec.swap(_recentEventStatistics);
    _recentEventStatistics.clear();

    for(auto &[key, statistics] : newVec) {
        if(statistics.empty()) {
            continue;
        }

        auto avgStatistics = _averagedStatistics.find(key);

        auto min = std::ranges::min_element(statistics, [](const StatisticEntry &a, const StatisticEntry &b){return a.processingTimeRequired < b.processingTimeRequired; })->processingTimeRequired;
        auto max = std::ranges::max_element(statistics, [](const StatisticEntry &a, const StatisticEntry &b){return a.processingTimeRequired < b.processingTimeRequired; })->processingTimeRequired;
        auto avg = std::accumulate(begin(statistics), end(statistics), 0L, [](int64_t i, const StatisticEntry &entry){ return i + entry.processingTimeRequired; }) / static_cast<int64_t>(statistics.size());

        if(avgStatistics == end(_averagedStatistics)) {
            _averagedStatistics.emplace(key, std::vector<AveragedStatisticEntry>{{AveragedStatisticEntry{now, min, max, avg, static_cast<int64_t>(statistics.size())}}});
        } else {
            avgStatistics->second.emplace_back(now, min, max, avg, statistics.size());
        }
    }
}

const Ichor::unordered_map<uint64_t, std::vector<Ichor::v1::StatisticEntry>> &Ichor::v1::EventStatisticsService::getRecentStatistics() const noexcept {
    return _recentEventStatistics;
}

const Ichor::unordered_map<uint64_t, std::vector<Ichor::v1::AveragedStatisticEntry>> &Ichor::v1::EventStatisticsService::getAverageStatistics() const noexcept {
    return _averagedStatistics;
}
