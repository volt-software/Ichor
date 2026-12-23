#include "Common.h"
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/coroutines/AsyncManualResetEvent.h>
#include <ichor/Filter.h>
#include "TestServices/UselessService.h"
#include "TestServices/RegistrationCheckerService.h"
#include "TestServices/MultipleSeparateDependencyRequestsService.h"

class ScopeFilter final {
public:
    explicit ScopeFilter(std::string _scope) : scope(std::move(_scope)) {}

    [[nodiscard]] bool matches(ILifecycleManager const &manager) const noexcept {
        if(manager.getDependencyRegistry() == nullptr) {
            fmt::print("ScopeFilter does not match, missing registry {}:{}\n", manager.serviceId(), manager.implementationName());
            return false;
        }

        for(auto const &[interfaceHash, depTuple] : manager.getDependencyRegistry()->_registrations) {
            if(interfaceHash != typeNameHash<IUselessService>()) {
                continue;
            }

            auto &props = std::get<tl::optional<Properties>>(depTuple);

            if(props) {
                for (auto const &[key, prop] : *props) {
                    fmt::print("depprop {} {}\n", key, prop);

                    auto const *scopeVal = Ichor::v1::any_cast<std::string const *>(&prop);
                    if(key == "scope" && scopeVal != nullptr && *scopeVal == scope) {
                        fmt::print("ScopeFilter matches {}:{}\n", manager.serviceId(), manager.implementationName());
                        return true;
                    }
                }
            }
        }

        fmt::print("ScopeFilter does not match {}:{}\n", manager.serviceId(), manager.implementationName());
        return false;
    }

    [[nodiscard]] std::string getDescription() const noexcept {
        std::string s;
        fmt::format_to(std::back_inserter(s), "ScopeFilter {}", scope);
        return s;
    }

    std::string scope;
};

TEST_CASE("DependencyManager: QuitOnQuitEvent") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<UselessService>();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    REQUIRE(dm.isRunning());

    queue->pushEvent<QuitEvent>(ServiceIdType{0});

    t.join();

    REQUIRE_FALSE(dm.isRunning());
}

TEST_CASE("DependencyManager: Check Registrations") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<RegistrationCheckerService>();
        dm.createServiceManager<UselessService, IUselessService>();
        dm.createServiceManager<Ichor::UselessService, Ichor::IUselessService>();
        queue->start(CaptureSigInt);
    });

    t.join();

    REQUIRE_FALSE(dm.isRunning());
}

TEST_CASE("DependencyManager: Check Multiple Registrations Different Properties") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();

    dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
    dm.createServiceManager<MultipleSeparateDependencyRequestsService>();
    dm.createServiceManager<UselessService, IUselessService>(ServiceMeta{}.filter(ScopeFilter{"scope_one"}));
    dm.createServiceManager<UselessService, IUselessService>(ServiceMeta{}.filter(ScopeFilter{"scope_two"}));
    dm.createServiceManager<UselessService, IUselessService>(ServiceMeta{}.filter(ScopeFilter{"scope_three"}));
    queue->start(CaptureSigInt);

    REQUIRE_FALSE(dm.isRunning());
}

TEST_CASE("DependencyManager: Get services functions") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    ServiceIdType uselessSvcId{};
    Uuid loggerUuid{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        loggerUuid = dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>()->getServiceGid();
        uselessSvcId = dm.createServiceManager<UselessService, IUselessService>()->getServiceId();
        dm.createServiceManager<Ichor::UselessService, Ichor::IUselessService>();
        queue->start(CaptureSigInt);
    });

    waitForRunning(dm);

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        REQUIRE(dm.getServiceCount() == 5);

        auto svc = dm.getIService(uselessSvcId);
        REQUIRE(svc.has_value());
        REQUIRE(svc.value()->getServiceId() == uselessSvcId);
        REQUIRE(svc.value()->getServiceName() == typeName<UselessService>());

        auto loggerSvc = dm.getIService(loggerUuid);
        REQUIRE(loggerSvc.has_value());
        REQUIRE(loggerSvc.value()->getServiceGid() == loggerUuid);

        auto uselessSvcs = dm.getAllServicesOfType<IUselessService>();
        REQUIRE(uselessSvcs.size() == 2);

        auto startedSvc = dm.getStartedServices<IUselessService>();
        REQUIRE(startedSvc.size() == 2);

        queue->pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();

    REQUIRE_FALSE(dm.isRunning());
}

TEST_CASE("DependencyManager: RunFunctionEventAsync thread") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::thread::id testThreadId = std::this_thread::get_id();
    std::thread::id dmThreadId;

    // REQUIRE(Ichor::Detail::_local_dm == nullptr); TODO

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dmThreadId = std::this_thread::get_id();
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<UselessService>();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    REQUIRE(dm.isRunning());

    // REQUIRE(Ichor::Detail::_local_dm == nullptr); TODO

    AsyncManualResetEvent evt;

    queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
        REQUIRE(Ichor::v1::Detail::_local_dm == &dm);
        REQUIRE(testThreadId != std::this_thread::get_id());
        REQUIRE(dmThreadId == std::this_thread::get_id());
        co_await evt;
        REQUIRE(Ichor::v1::Detail::_local_dm == &dm);
        REQUIRE(testThreadId != std::this_thread::get_id());
        REQUIRE(dmThreadId == std::this_thread::get_id());
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        co_return {};
    });

    runForOrQueueEmpty(dm);

    // REQUIRE(Ichor::Detail::_local_dm == nullptr); TODO

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        REQUIRE(Ichor::v1::Detail::_local_dm == &dm);
        REQUIRE(testThreadId != std::this_thread::get_id());
        REQUIRE(dmThreadId == std::this_thread::get_id());
        evt.set();
    });

    t.join();

    REQUIRE_FALSE(dm.isRunning());
}

TEST_CASE("DependencyManager: Registration classes reset") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<UselessService>();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    REQUIRE(dm.isRunning());

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        REQUIRE(queue->size() == 1);
        {
            EventHandlerRegistration reg{CallbackKey{.id=ServiceIdType{234}, .type=345}, std::chrono::milliseconds(12)};
            REQUIRE(queue->size() == 1);
            reg.reset();
            REQUIRE(queue->size() == 2);
            reg.reset();
            REQUIRE(queue->size() == 2);
        }
        REQUIRE(queue->size() == 2);
        {
            EventInterceptorRegistration reg{ServiceIdType{234}, 345, 456, std::chrono::milliseconds(56)};
            REQUIRE(queue->size() == 2);
            reg.reset();
            REQUIRE(queue->size() == 3);
            reg.reset();
            REQUIRE(queue->size() == 3);
        }
        REQUIRE(queue->size() == 3);
        {
            DependencyTrackerRegistration reg{ServiceIdType{234}, 345, std::chrono::milliseconds(12)};
            REQUIRE(queue->size() == 3);
            reg.reset();
            REQUIRE(queue->size() == 4);
            reg.reset();
            REQUIRE(queue->size() == 4);
        }
        REQUIRE(queue->size() == 4);

        queue->pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("DependencyManager: Registration classes move assign") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<UselessService>();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    REQUIRE(dm.isRunning());

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        REQUIRE(queue->size() == 1);
        {
            EventHandlerRegistration reg{CallbackKey{.id=ServiceIdType{234}, .type=345}, std::chrono::milliseconds(12)};
            reg = EventHandlerRegistration{CallbackKey{.id=ServiceIdType{345}, .type=456}, std::chrono::milliseconds(23)};
            REQUIRE(queue->size() == 2);
        }
        REQUIRE(queue->size() == 3);
        {
            EventInterceptorRegistration reg{ServiceIdType{234}, 345, 456, std::chrono::milliseconds(56)};
            reg = EventInterceptorRegistration{ServiceIdType{432}, 543, 654, std::chrono::milliseconds(76)};
            REQUIRE(queue->size() == 4);
        }
        REQUIRE(queue->size() == 5);
        {
            DependencyTrackerRegistration reg{ServiceIdType{234}, 345, std::chrono::milliseconds(12)};
            reg = DependencyTrackerRegistration{ServiceIdType{345}, 456, std::chrono::milliseconds(23)};
            REQUIRE(queue->size() == 6);
        }
        REQUIRE(queue->size() == 7);

        queue->pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("DependencyManager: Registration classes move construct") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<UselessService>();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    REQUIRE(dm.isRunning());

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        REQUIRE(queue->size() == 1);
        {
            EventHandlerRegistration reg{EventHandlerRegistration{CallbackKey{.id=ServiceIdType{345}, .type=456}, std::chrono::milliseconds(23)}};
        }
        REQUIRE(queue->size() == 2);
        {
            EventInterceptorRegistration reg{EventInterceptorRegistration{ServiceIdType{234}, 345, 456, std::chrono::milliseconds(56)}};
        }
        REQUIRE(queue->size() == 3);
        {
            DependencyTrackerRegistration reg{DependencyTrackerRegistration{ServiceIdType{345}, 456, std::chrono::milliseconds(23)}};
        }
        REQUIRE(queue->size() == 4);

        queue->pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("DependencyManager: Global Interceptor") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    uint64_t preIntercepted{};
    uint64_t postIntercepted{};
    auto evtInterceptor = dm.registerGlobalEventInterceptor<InsertServiceEvent>([&](InsertServiceEvent const &evt) -> bool {
        preIntercepted++;
        return true;
    }, [&](InsertServiceEvent const &evt, bool processed) {
        postIntercepted++;
    });
    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<UselessService>();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    REQUIRE(dm.isRunning());

    REQUIRE(preIntercepted == 2);
    REQUIRE(postIntercepted == 2);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        evtInterceptor.reset();
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

namespace {
    struct DependsOnUselessService final : public AdvancedService<DependsOnUselessService> {
        DependsOnUselessService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
            reg.registerDependency<IUselessService>(this, DependencyFlags::REQUIRED);
        }
        ~DependsOnUselessService() final = default;

    private:
        void addDependencyInstance(Ichor::ScopedServiceProxy<IUselessService*>, IService &) {
        }

        void removeDependencyInstance(Ichor::ScopedServiceProxy<IUselessService*>, IService&) {
        }

        friend DependencyRegister;
    };
}

TEST_CASE("DependencyManager: removing a service runs the DependencyUndoRequestEvent interceptors") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    ServiceIdType svcId{};
    uint64_t undoPreIntercepted{};
    uint64_t undoPostIntercepted{};
    // Removing a service used to run the interceptors of the event being processed (here a StopServiceEvent) for its DependencyUndoRequestEvents,
    // which casts those to the wrong type, instead of these
    auto undoInterceptor = dm.registerGlobalEventInterceptor<DependencyUndoRequestEvent>([&](DependencyUndoRequestEvent const &evt) -> bool {
        if(evt.originatingService == svcId) {
            undoPreIntercepted++;
        }
        return AllowOthersHandling;
    }, [&](DependencyUndoRequestEvent const &evt, bool) {
        if(evt.originatingService == svcId) {
            undoPostIntercepted++;
        }
    });
    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<UselessService, IUselessService>();
        svcId = dm.createServiceManager<DependsOnUselessService>()->getServiceId();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, svcId, true);
    });

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        auto const svcs = dm.getAllServices();
        REQUIRE(svcs.find(svcId) == svcs.end());
        // One for its one dependency
        REQUIRE(undoPreIntercepted == 1);
        REQUIRE(undoPostIntercepted == 1);
        undoInterceptor.reset();
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

namespace {
    /// Ichor's any doesn't hold pointers. Passed with make_unformattable_any.
    struct InjectedIdsRef {
        std::vector<ServiceIdType> *ids;
    };

    /// Records which IUselessServices it gets: one, it doesn't allow multiple
    struct RecordsUselessService final : public AdvancedService<RecordsUselessService> {
        RecordsUselessService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)), _injected(Ichor::v1::getProperty<InjectedIdsRef>(getProperties(), "Injected").ids) {
            reg.registerDependency<IUselessService>(this, DependencyFlags::REQUIRED);
        }
        ~RecordsUselessService() final = default;

    private:
        void addDependencyInstance(Ichor::ScopedServiceProxy<IUselessService*>, IService &isvc) {
            _injected->push_back(isvc.getServiceId());
        }

        void removeDependencyInstance(Ichor::ScopedServiceProxy<IUselessService*>, IService&) {
        }

        friend DependencyRegister;

        std::vector<ServiceIdType> *_injected;
    };

    /// An IUselessService that can have properties, such as a Filter
    struct UselessServiceWithProperties final : public IUselessService, public AdvancedService<UselessServiceWithProperties> {
        explicit UselessServiceWithProperties(Properties props) : AdvancedService(std::move(props)) {}
        ~UselessServiceWithProperties() final = default;
    };

    Properties recordingInto(std::vector<ServiceIdType> &ids) {
        Properties props{};
        props.emplace("Injected", Ichor::v1::make_unformattable_any<InjectedIdsRef>(InjectedIdsRef{&ids}));
        return props;
    }

    ServiceMeta onlyFor(ServiceIdType svcId) {
        return ServiceMeta{}.filter(ServiceIdFilterEntry{svcId});
    }
}

TEST_CASE("DependencyManager: a provider whose Filter is for one service, active before that service is inserted, is injected into it") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::vector<ServiceIdType> injectedIntoTarget{};
    std::vector<ServiceIdType> injectedIntoOther{};
    ServiceIdType providerId{};
    ServiceIdType targetId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<RecordsUselessService>(recordingInto(injectedIntoOther));
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    // The provider needs the id of the service it is for before that one exists: the next one after the provider
    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        targetId = ServiceIdType{Ichor::v1::Detail::_serviceIdCounter.load(std::memory_order_relaxed) + 1};
        providerId = dm.createServiceManager<UselessServiceWithProperties, IUselessService>(onlyFor(targetId))->getServiceId();
    });

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        REQUIRE(dm.getAllServices().find(providerId)->second->getServiceState() == ServiceState::ACTIVE);
        REQUIRE(dm.createServiceManager<RecordsUselessService>(recordingInto(injectedIntoTarget))->getServiceId() == targetId);
    });

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        REQUIRE(injectedIntoTarget == std::vector<ServiceIdType>{providerId});
        REQUIRE(injectedIntoOther.empty());
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("DependencyManager: a dependency that takes one provider gets the first of the active ones in the DependencyManager's services") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::vector<ServiceIdType> injected{};
    std::vector<ServiceIdType> providers{};
    ServiceIdType removedId{};
    tl::optional<ServiceIdType> firstBeforeRemoving{};
    constexpr uint64_t PROVIDERS = 8;

    auto const firstProvider = [&]() {
        for(auto const &[svcId, svc] : dm.getAllServices()) {
            if(std::ranges::find(providers, svcId) != providers.end()) {
                return tl::optional<ServiceIdType>{svcId};
            }
        }
        return tl::optional<ServiceIdType>{};
    };

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        removedId = dm.createServiceManager<UselessService2>()->getServiceId();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    // After the service that gets removed
    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        for(uint64_t i = 0; i < PROVIDERS; i++) {
            providers.push_back(dm.createServiceManager<UselessService, IUselessService>()->getServiceId());
        }
    });

    runForOrQueueEmpty(dm);

    // Removing a service before the providers changes their order in the DependencyManager's services, away from the order they were
    // inserted in
    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        firstBeforeRemoving = firstProvider();
        dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, removedId, true);
    });

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        dm.createServiceManager<RecordsUselessService>(recordingInto(injected));
    });

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        auto const first = firstProvider();
        REQUIRE(first.has_value());
        // Otherwise this doesn't test anything: the services' container doesn't reorder on removal anymore
        REQUIRE(first != firstBeforeRemoving);
        REQUIRE(injected == std::vector<ServiceIdType>{*first});
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("DependencyManager: a provider whose Filter is for one service stays for that service only after it is removed") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::vector<ServiceIdType> injectedIntoTarget{};
    std::vector<ServiceIdType> injectedIntoLater{};
    ServiceIdType targetId{};
    ServiceIdType providerId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        targetId = dm.createServiceManager<RecordsUselessService>(recordingInto(injectedIntoTarget))->getServiceId();
        providerId = dm.createServiceManager<UselessServiceWithProperties, IUselessService>(onlyFor(targetId))->getServiceId();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        REQUIRE(injectedIntoTarget == std::vector<ServiceIdType>{providerId});
        dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, targetId, true);
    });

    runForOrQueueEmpty(dm);

    // The provider comes online again without the service it is for, and a new service that requests it doesn't get it
    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        auto const svcs = dm.getAllServices();
        REQUIRE(svcs.find(targetId) == svcs.end());
        dm.createServiceManager<RecordsUselessService>(recordingInto(injectedIntoLater));
        dm.getEventQueue().pushEventWithDeadline<StopServiceEvent>(ServiceIdType{0}, DEFAULT_DEADLINE, providerId);
        dm.getEventQueue().pushEventWithDeadline<StartServiceEvent>(ServiceIdType{0}, DEFAULT_DEADLINE + std::chrono::milliseconds(10), providerId);
    });

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        REQUIRE(dm.getAllServices().find(providerId)->second->getServiceState() == ServiceState::ACTIVE);
        REQUIRE(injectedIntoLater.empty());
        dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, providerId, true);
    });

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        auto const svcs = dm.getAllServices();
        REQUIRE(svcs.find(providerId) == svcs.end());
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

// The DependencyManager reads some properties of a service when it inserts it, such as its Filter: they can't change afterwards
static_assert(std::is_same_v<decltype(std::declval<IService&>().getProperties()), Properties const &>, "a service's properties can only be read");

TEST_CASE("DependencyManager: reading properties with the helpers") {
    Properties props{};
    props.emplace("Port", Ichor::v1::make_any<uint16_t>(static_cast<uint16_t>(8080)));
    props.emplace("Address", Ichor::v1::make_any<std::string>("localhost"));

    REQUIRE(Ichor::v1::getProperty<uint16_t>(props, "Port") == 8080);
    REQUIRE(Ichor::v1::getProperty<std::string>(props, "Address") == "localhost");
    REQUIRE(Ichor::v1::findProperty<uint16_t>(props, "Missing") == nullptr);
    // The wrong type is the same as missing, instead of a bad_any_cast
    REQUIRE(Ichor::v1::findProperty<uint32_t>(props, "Port") == nullptr);
    REQUIRE(Ichor::v1::getPropertyOr<uint16_t>(props, "Port", 1) == 8080);
    REQUIRE(Ichor::v1::getPropertyOr<uint16_t>(props, "Missing", 1) == 1);
    REQUIRE(props.size() == 2);
}

namespace {
    struct PortConfig final {
        uint16_t port{80};
    };

    std::atomic<uint16_t> startedWithPort{};

    /// Only a constructor with a Config, and dependencies
    struct ConfiguredService final : public AdvancedService<ConfiguredService> {
        using Config = PortConfig;

        ConfiguredService(DependencyRegister &reg, Properties props, Config config) : AdvancedService(std::move(props)), _config(config) {
            reg.registerDependency<IUselessService>(this, DependencyFlags::REQUIRED);
        }
        ~ConfiguredService() final = default;

    private:
        Task<tl::expected<void, Ichor::StartError>> start() final {
            startedWithPort.store(_config.port, std::memory_order_release);
            co_return {};
        }

        void addDependencyInstance(Ichor::ScopedServiceProxy<IUselessService*>, IService &) {
        }

        void removeDependencyInstance(Ichor::ScopedServiceProxy<IUselessService*>, IService&) {
        }

        friend DependencyRegister;

        Config _config;
    };

    std::atomic<uint16_t> startedWithoutDependenciesWithPort{};

    /// Only a constructor with a Config, without dependencies
    struct ConfiguredServiceWithoutDependencies final : public AdvancedService<ConfiguredServiceWithoutDependencies> {
        using Config = PortConfig;

        ConfiguredServiceWithoutDependencies(Properties props, Config config) : AdvancedService(std::move(props)), _config(config) {}
        ~ConfiguredServiceWithoutDependencies() final = default;

    private:
        Task<tl::expected<void, Ichor::StartError>> start() final {
            startedWithoutDependenciesWithPort.store(_config.port, std::memory_order_release);
            co_return {};
        }

        Config _config;
    };
}

TEST_CASE("DependencyManager: services with a typed Config get it") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    startedWithPort = 0;
    startedWithoutDependenciesWithPort = 0;

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<UselessService, IUselessService>();
        dm.createServiceManager<ConfiguredService>(PortConfig{.port = 8080});
        dm.createServiceManager<ConfiguredServiceWithoutDependencies>(PortConfig{.port = 9090}, Properties{}, DEFAULT_DEADLINE);
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);
    queue->pushEvent<QuitEvent>(ServiceIdType{0});
    t.join();

    REQUIRE(startedWithPort.load(std::memory_order_acquire) == 8080);
    REQUIRE(startedWithoutDependenciesWithPort.load(std::memory_order_acquire) == 9090);
}

TEST_CASE("DependencyManager: removing a service stops the services that require it, without removing them") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::vector<ServiceIdType> injected{};
    ServiceIdType providerId{};
    ServiceIdType dependentId{};
    ServiceIdType secondProviderId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        providerId = dm.createServiceManager<UselessService, IUselessService>()->getServiceId();
        dependentId = dm.createServiceManager<RecordsUselessService>(recordingInto(injected))->getServiceId();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        REQUIRE(injected == std::vector<ServiceIdType>{providerId});
        dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, providerId, true);
    });

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        auto const svcs = dm.getAllServices();
        REQUIRE(svcs.find(providerId) == svcs.end());
        REQUIRE(svcs.find(dependentId) != svcs.end());
        REQUIRE(svcs.find(dependentId)->second->getServiceState() == ServiceState::INSTALLED);
        // And it starts again with another one
        secondProviderId = dm.createServiceManager<UselessService, IUselessService>()->getServiceId();
    });

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
        REQUIRE(injected == std::vector<ServiceIdType>{providerId, secondProviderId});
        REQUIRE(dm.getAllServices().find(dependentId)->second->getServiceState() == ServiceState::ACTIVE);
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}
