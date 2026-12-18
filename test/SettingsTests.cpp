// The settings of a service (its properties and Config) can change at run time, its ServiceMeta can't
#include "Common.h"
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/coroutines/AsyncManualResetEvent.h>
#include <ichor/services/logging/CoutLogger.h>
#include <ichor/services/logging/LoggerFactory.h>
#include <ichor/services/logging/NullLogger.h>
#include <ichor/services/metrics/EventStatisticsService.h>
#include <ichor/services/timer/TimerFactoryFactory.h>
#include <ichor/services/clock/ChronoClock.h>
#include <ichor/Filter.h>
#include "TestServices/UselessService.h"

using namespace Ichor;
using namespace Ichor::v1;

namespace {
    struct IWanted {
    protected:
        ~IWanted() = default;
    };

    struct Wanted final : public IWanted, public AdvancedService<Wanted> {
        Wanted() = default;
        ~Wanted() final = default;
    };

    struct Record final {
        std::vector<uint64_t> limitsSeen; // in start(), and each time it changes
        std::vector<size_t> changes; // the amount of properties in each change
        std::thread::id changedOn;
    };

    struct SettableConfig final {
        uint64_t limit{};
        Record *record{};
    };

    struct SettableService final : public AdvancedService<SettableService> {
        using Config = SettableConfig;

        SettableService(DependencyRegister &reg, Properties props, Config config) : AdvancedService(std::move(props)), _config(config) {
            reg.registerDependency<IWanted>(this, DependencyFlags::REQUIRED);
        }
        ~SettableService() final = default;

        void onConfigChanged(Config config) {
            config.record = _config.record;
            _config = config;
            _config.record->limitsSeen.push_back(_config.limit);
            _config.record->changedOn = std::this_thread::get_id();
        }

    private:
        Task<tl::expected<void, StartError>> start() final {
            _config.record->limitsSeen.push_back(_config.limit + getPropertyOr<uint64_t>(getProperties(), "Extra", 0));
            co_return {};
        }

        void onPropertiesChanged(Properties const &changed) final {
            _config.record->changes.push_back(changed.size());
            _config.record->limitsSeen.push_back(_config.limit + getPropertyOr<uint64_t>(getProperties(), "Extra", 0));
            _config.record->changedOn = std::this_thread::get_id();
        }

        void addDependencyInstance(Ichor::ScopedServiceProxy<IWanted*>, IService &) {}
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IWanted*>, IService &) {}

        friend DependencyRegister;

        Config _config;
    };

    /// Has neither properties nor a Config of its own
    struct ConstructorInjected final {
        explicit ConstructorInjected(ScopedServiceProxy<IWanted>) {}
    };

    struct SelectsConfig final {
        std::vector<ServiceIdType> *injected;
    };

    struct SelectsWanted final : public AdvancedService<SelectsWanted> {
        using Config = SelectsConfig;

        SelectsWanted(DependencyRegister &reg, Properties props, Config config) : AdvancedService(std::move(props)), _injected(config.injected) {
            reg.registerDependency<IWanted>(this, DependencyFlags::REQUIRED, Select::where("scope", "a"));
        }
        ~SelectsWanted() final = default;

    private:
        void addDependencyInstance(Ichor::ScopedServiceProxy<IWanted*>, IService &isvc) {
            _injected->push_back(isvc.getServiceId());
        }
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IWanted*>, IService &) {}

        friend DependencyRegister;

        std::vector<ServiceIdType> *_injected;
    };

    template <typename Fn>
    void onQueue(PriorityQueue &queue, DependencyManager &dm, Fn &&fn) {
        queue.pushEvent<RunFunctionEvent>(ServiceIdType{0}, std::forward<Fn>(fn));
        runForOrQueueEmpty(dm);
    }

    ServiceState stateOf(DependencyManager &dm, ServiceIdType svcId) {
        auto const svcs = dm.getAllServices();
        auto const svc = svcs.find(svcId);
        return svc == svcs.end() ? ServiceState::UNINSTALLED : svc->second->getServiceState();
    }

    Properties extra(uint64_t value) {
        return Properties{{"Extra", Ichor::v1::make_any<uint64_t>(value)}};
    }
}

static_assert(TakesConfigAtRunTime<SettableService>);
static_assert(TakesConfigAtRunTime<EventStatisticsService>);
static_assert(!TakesConfigAtRunTime<SelectsWanted>);

TEST_CASE("SettingsTests: changing properties and config from another thread") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    Record record{};
    ServiceIdType svcId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        Properties props = extra(1);
        props.emplace("Other", Ichor::v1::make_any<bool>(true));
        svcId = dm.createServiceManager<SettableService>(SettableConfig{.limit = 10, .record = &record}, std::move(props))->getServiceId();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    // Not started yet, its dependency is missing: start() gets the new settings
    dm.updateProperties(svcId, extra(2));
    dm.updateConfig<SettableService>(svcId, SettableConfig{.limit = 20});
    onQueue(*queue, dm, [&]() {
        REQUIRE(record.limitsSeen == std::vector<uint64_t>{12, 20});
        REQUIRE(stateOf(dm, svcId) == ServiceState::INSTALLED);
        dm.createServiceManager<Wanted, IWanted>();
    });
    onQueue(*queue, dm, [&]() {
        REQUIRE(record.limitsSeen == std::vector<uint64_t>{12, 20, 22});
        REQUIRE(stateOf(dm, svcId) == ServiceState::ACTIVE);
        record.limitsSeen.clear();
        record.changes.clear();
    });

    // While it runs, without restarting it
    Properties changes = extra(3);
    changes.emplace("New", Ichor::v1::make_any<bool>(false));
    dm.updateProperties(svcId, std::move(changes));
    dm.updateConfig<SettableService>(svcId, SettableConfig{.limit = 30});
    onQueue(*queue, dm, [&]() {
        REQUIRE(record.limitsSeen == std::vector<uint64_t>{23, 30});
        REQUIRE(record.changes == std::vector<size_t>{2});
        REQUIRE(record.changedOn == std::this_thread::get_id());
        auto const &props = (*dm.getIService(svcId))->getProperties();
        REQUIRE(props.size() == 3);
        REQUIRE(getProperty<uint64_t>(props, "Extra") == 3);
        REQUIRE(getProperty<bool>(props, "Other"));
        REQUIRE(!getProperty<bool>(props, "New"));
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("SettingsTests: a config of another type, and services that don't exist or don't take one, are left alone") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    Record record{};
    ServiceIdType svcId{};
    ServiceIdType injected{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<Wanted, IWanted>();
        svcId = dm.createServiceManager<SettableService>(SettableConfig{.limit = 10, .record = &record})->getServiceId();
        injected = dm.createServiceManager<ConstructorInjected>()->getServiceId();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    dm.updateConfig<EventStatisticsService>(svcId, EventStatisticsConfig{});
    dm.updateConfig<SettableService>(injected, SettableConfig{.limit = 20});
    dm.updateConfig<SettableService>(ServiceIdType{1'000'000}, SettableConfig{.limit = 20});
    dm.updateProperties(ServiceIdType{1'000'000}, extra(1));
    // A constructor injected service has properties, if only for others to read
    dm.updateProperties(injected, extra(4));
    onQueue(*queue, dm, [&]() {
        REQUIRE(record.limitsSeen == std::vector<uint64_t>{10});
        REQUIRE(stateOf(dm, svcId) == ServiceState::ACTIVE);
        REQUIRE(stateOf(dm, injected) == ServiceState::ACTIVE);
        REQUIRE(getProperty<uint64_t>((*dm.getIService(injected))->getProperties(), "Extra") == 4);
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("SettingsTests: changing properties doesn't change the labels services are selected by") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    ServiceIdType labelled{};
    ServiceIdType notLabelled{};
    ServiceIdType selects{};
    std::vector<ServiceIdType> injected{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        labelled = dm.createServiceManager<Wanted, IWanted>(ServiceMeta{}.label("scope", "a").filter(LabelFilterEntry<bool, true>{"unused", true}))->getServiceId();
        notLabelled = dm.createServiceManager<Wanted, IWanted>()->getServiceId();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    dm.updateProperties(labelled, Properties{{"scope", Ichor::v1::make_any<std::string>("b")}});
    dm.updateProperties(notLabelled, Properties{{"scope", Ichor::v1::make_any<std::string>("a")}});
    onQueue(*queue, dm, [&]() {
        selects = dm.createServiceManager<SelectsWanted>(SelectsConfig{&injected})->getServiceId();
    });
    onQueue(*queue, dm, [&]() {
        REQUIRE(stateOf(dm, selects) == ServiceState::ACTIVE);
        REQUIRE(injected == std::vector<ServiceIdType>{labelled});

        auto const meta = dm.getServiceMeta(labelled);
        REQUIRE(meta.has_value());
        REQUIRE(getProperty<std::string>((*meta)->labels(), "scope") == "a");
        REQUIRE((*meta)->filter() != nullptr);
        REQUIRE((*dm.getServiceMeta(notLabelled))->labels().empty());
        REQUIRE(!dm.getServiceMeta(ServiceIdType{1'000'000}).has_value());
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("SettingsTests: loggers take a new log level from their properties") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    IFrameworkLogger *frameworkLogger{};
    ServiceIdType frameworkLoggerId{};
    ServiceIdType loggerId{};
    ServiceIdType factoryId{};

    auto const level = [](std::string key, LogLevel value) {
        return Properties{{std::move(key), Ichor::v1::make_any<LogLevel>(value)}};
    };

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        auto logger = dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>(level("LogLevel", LogLevel::LOG_ERROR));
        frameworkLogger = logger.get();
        frameworkLoggerId = logger->getServiceId();
        loggerId = dm.createServiceManager<CoutLogger, ILogger>(level("LogLevel", LogLevel::LOG_INFO))->getServiceId();
        factoryId = dm.createServiceManager<LoggerFactory<NullLogger>, ILoggerFactory>(level("DefaultLogLevel", LogLevel::LOG_INFO))->getServiceId();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    onQueue(*queue, dm, [&]() {
        REQUIRE(frameworkLogger->getLogLevel() == LogLevel::LOG_ERROR);
        REQUIRE(dm.getService<ILogger>(loggerId)->first->getLogLevel() == LogLevel::LOG_INFO);
        REQUIRE(dm.getService<ILoggerFactory>(factoryId)->first->getDefaultLogLevel() == LogLevel::LOG_INFO);
    });

    dm.updateProperties(frameworkLoggerId, level("LogLevel", LogLevel::LOG_WARN));
    dm.updateProperties(loggerId, level("LogLevel", LogLevel::LOG_DEBUG));
    dm.updateProperties(loggerId, extra(1)); // not about the level
    dm.updateProperties(factoryId, level("DefaultLogLevel", LogLevel::LOG_WARN));
    onQueue(*queue, dm, [&]() {
        REQUIRE(frameworkLogger->getLogLevel() == LogLevel::LOG_WARN);
        REQUIRE(dm.getService<ILogger>(loggerId)->first->getLogLevel() == LogLevel::LOG_DEBUG);
        REQUIRE(dm.getService<ILoggerFactory>(factoryId)->first->getDefaultLogLevel() == LogLevel::LOG_WARN);
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("SettingsTests: the EventStatisticsService takes a new averaging interval while it runs") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    ServiceIdType statisticsId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<CoutLogger, ILogger>();
        dm.createServiceManager<TimerFactoryFactory>();
        dm.createServiceManager<ChronoClock, IClock>();
        statisticsId = dm.createServiceManager<EventStatisticsService, IEventStatisticsService>(EventStatisticsConfig{.averagingInterval = std::chrono::hours{1}})->getServiceId();
        queue->start(CaptureSigInt);
    });

    auto const averaged = [&]() {
        bool ret{};
        onQueue(*queue, dm, [&]() {
            auto const svc = dm.getService<IEventStatisticsService>(statisticsId);
            ret = svc && !svc->first->getAverageStatistics().empty();
        });
        return ret;
    };

    runForOrQueueEmpty(dm);
    REQUIRE(!averaged());
    dm.updateConfig<EventStatisticsService>(statisticsId, EventStatisticsConfig{.averagingInterval = std::chrono::milliseconds{5}});

    bool done{};
    for(auto const until = std::chrono::steady_clock::now() + std::chrono::seconds{10}; !done && std::chrono::steady_clock::now() < until;) {
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
        done = averaged();
    }
    REQUIRE(done);

    queue->pushEvent<QuitEvent>(ServiceIdType{0});
    t.join();
}
