#pragma once

#include <ichor/dependency_management/AdvancedService.h>
#include <ichor/dependency_management/DependencyRegistrations.h>
#include <ichor/services/logging/Logger.h>
#include <ichor/services/timer/ITimerFactory.h>
#include <ichor/services/clock/IClock.h>
#include <chrono>
#include <ichor/ScopedServiceProxy.h>

namespace Ichor::v1 {

    struct StatisticEntry {
        StatisticEntry() = default;
        StatisticEntry(int64_t _timestamp, int64_t _processingTimeRequired) : timestamp(_timestamp), processingTimeRequired(_processingTimeRequired) {}
        int64_t timestamp{};
        int64_t processingTimeRequired{};
    };

    struct AveragedStatisticEntry {
        AveragedStatisticEntry() = default;
        AveragedStatisticEntry(int64_t _timestamp, int64_t _minProcessingTimeRequired, int64_t _maxProcessingTimeRequired, int64_t _avgProcessingTimeRequired, int64_t _occurrences) :
            timestamp(_timestamp), minProcessingTimeRequired(_minProcessingTimeRequired), maxProcessingTimeRequired(_maxProcessingTimeRequired), avgProcessingTimeRequired(_avgProcessingTimeRequired),
            occurrences(_occurrences) {}
        int64_t timestamp{};
        int64_t minProcessingTimeRequired{};
        int64_t maxProcessingTimeRequired{};
        int64_t avgProcessingTimeRequired{};
        int64_t occurrences{};
    };

    class IEventStatisticsService {
    public:
        [[nodiscard]] virtual const unordered_map<uint64_t, std::vector<StatisticEntry>>& getRecentStatistics() const noexcept = 0;
        [[nodiscard]] virtual const unordered_map<uint64_t, std::vector<AveragedStatisticEntry>>& getAverageStatistics() const noexcept = 0;

    protected:
        ~IEventStatisticsService() = default;
    };

    struct EventStatisticsConfig final {
        /// Log the statistics when the service stops
        bool showStatisticsOnStop{false};
        /// How often the recent statistics are averaged
        std::chrono::milliseconds averagingInterval{500};
    };

    class EventStatisticsService final : public IEventStatisticsService, public AdvancedService<EventStatisticsService> {
    public:
        using Config = EventStatisticsConfig;
        using Dependencies = Ichor::Dependencies<Required<ITimerFactory>, Required<ILogger>, Required<IClock>>;

        /// Create with createServiceManager<EventStatisticsService, IEventStatisticsService>(EventStatisticsConfig{...})
        EventStatisticsService(Properties props, Config config);
        /// The properties ShowStatisticsOnStop (bool, required) and AveragingIntervalMs (uint64_t) instead of a Config
        explicit EventStatisticsService(Properties const &props);
        ~EventStatisticsService() final = default;

        /// See DependencyManager::updateConfig()
        void onConfigChanged(Config config);

        [[nodiscard]] const unordered_map<uint64_t, std::vector<StatisticEntry>>& getRecentStatistics() const noexcept final;
        [[nodiscard]] const unordered_map<uint64_t, std::vector<AveragedStatisticEntry>>& getAverageStatistics() const noexcept final;
    private:
        bool preInterceptEvent(Event const &evt);
        void postInterceptEvent(Event const &evt, bool processed);

        void addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService &);
        void removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService&);

        void addDependencyInstance(Ichor::ScopedServiceProxy<ITimerFactory*> factory, IService &);
        void removeDependencyInstance(Ichor::ScopedServiceProxy<ITimerFactory*> factory, IService&);

        void addDependencyInstance(Ichor::ScopedServiceProxy<IClock*> clock, IService &);
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IClock*> clock, IService&);

        void calculateAverage();

        Task<tl::expected<void, Ichor::StartError>> start() final;
        Task<void> stop() final;

        friend DependencyRegister;
        friend DependencyManager;

        unordered_map<uint64_t, std::vector<StatisticEntry>> _recentEventStatistics;
        unordered_map<uint64_t, std::vector<AveragedStatisticEntry>> _averagedStatistics;
        unordered_map<uint64_t, std::string_view> _eventTypeToNameMapper;
        std::chrono::time_point<std::chrono::steady_clock> _startProcessingTimestamp{};
        Config _config;
        EventInterceptorRegistration _interceptorRegistration{};
        Ichor::ScopedServiceProxy<ILogger*> _logger {};
        Ichor::ScopedServiceProxy<ITimerFactory*> _timerFactory {};
        Ichor::ScopedServiceProxy<IClock*> _clock {};
        tl::optional<TimerRef> _timer{};
    };
}
