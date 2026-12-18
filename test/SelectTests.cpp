// Requesters choosing their providers with Select
#include "Common.h"
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/Filter.h>
#include <ichor/PropertyAccess.h>
#include <algorithm>

using namespace Ichor;
using namespace Ichor::v1;
using namespace std::string_literals;
using namespace std::string_view_literals;

namespace {
    struct IThing {
    protected:
        ~IThing() = default;
    };

    struct Thing final : public IThing, public AdvancedService<Thing> {
        Thing() = default;
        ~Thing() final = default;
    };

    struct RequesterConfig final {
        std::vector<ServiceIdType> *injected;
        std::vector<ServiceIdType> *removed;
        Select select;
        DependencyFlags flags{DependencyFlags::REQUIRED};
        /// A second registration of IThing, without Select, before the one with
        bool alsoUnselected{};
    };

    /// Requests IThing with a Select, records what it gets and loses
    struct Requester final : public AdvancedService<Requester> {
        using Config = RequesterConfig;

        Requester(DependencyRegister &reg, Properties props, Config config) : AdvancedService(std::move(props)), _injected(config.injected), _removed(config.removed) {
            if(config.alsoUnselected) {
                reg.registerDependency<IThing>(this, DependencyFlags::REQUIRED);
            }
            reg.registerDependency<IThing>(this, config.flags, std::move(config.select));
        }
        ~Requester() final = default;

    private:
        void addDependencyInstance(Ichor::ScopedServiceProxy<IThing*>, IService &isvc) {
            _injected->push_back(isvc.getServiceId());
        }
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IThing*>, IService &isvc) {
            if(_removed != nullptr) {
                _removed->push_back(isvc.getServiceId());
            }
        }

        friend DependencyRegister;

        std::vector<ServiceIdType> *_injected;
        std::vector<ServiceIdType> *_removed;
    };

    ServiceMeta scoped(std::string scope) {
        return ServiceMeta{}.label("scope", std::move(scope));
    }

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

    void removeService(DependencyManager &dm, ServiceIdType svcId) {
        dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, svcId, true);
    }
}

TEST_CASE("SelectTests: matching labels") {
    // The last one of a key counts
    auto const meta = ServiceMeta{}.label("scope", "b").label("scope", "a"sv).label("port", static_cast<uint16_t>(80)).label("level", LogLevel::LOG_WARN);
    auto const &labels = meta.labels();
    REQUIRE(labels.size() == 3);
    REQUIRE(meta.filter() == nullptr);
    REQUIRE(ServiceMeta{}.labels().empty());

    REQUIRE(Select{}.empty());
    REQUIRE(Select{}.matches(ServiceIdType{1}, labels));
    // String literals and string_views are compared as std::string
    REQUIRE(Select::where("scope", "a").matches(ServiceIdType{1}, labels));
    REQUIRE(Select::where("scope", "a"sv).matches(ServiceIdType{1}, labels));
    REQUIRE(!Select::where("scope", "b").matches(ServiceIdType{1}, labels));
    REQUIRE(!Select::where("missing", "a").matches(ServiceIdType{1}, labels));
    REQUIRE(Select::where("port", static_cast<uint16_t>(80)).matches(ServiceIdType{1}, labels));
    // Another type doesn't match, even with the same value
    REQUIRE(!Select::where("port", 80).matches(ServiceIdType{1}, labels));
    REQUIRE(Select::where("level", LogLevel::LOG_WARN).matches(ServiceIdType{1}, labels));
    REQUIRE(Select::where("scope", "a").andWhere("level", LogLevel::LOG_WARN).matches(ServiceIdType{1}, labels));
    REQUIRE(!Select::where("scope", "a").andWhere("level", LogLevel::LOG_INFO).matches(ServiceIdType{1}, labels));
    REQUIRE(Select::serviceId(ServiceIdType{1}).matches(ServiceIdType{1}, labels));
    REQUIRE(!Select::serviceId(ServiceIdType{1}).matches(ServiceIdType{2}, labels));
    REQUIRE(!Select::serviceId(ServiceIdType{1}).empty());
    REQUIRE(Select::where("scope", "a").getDescription() == "Select scope=a");
}

TEST_CASE("SelectTests: requesters only get the providers they select, whichever comes first") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::vector<ServiceIdType> injectedA{};
    std::vector<ServiceIdType> injectedB{};
    std::vector<ServiceIdType> injectedAll{};
    std::vector<ServiceIdType> injectedAny{};
    ServiceIdType thingA{};
    ServiceIdType thingA2{};
    ServiceIdType thingB{};
    ServiceIdType requesterB{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<Thing, IThing>(scoped("c"));
        thingA = dm.createServiceManager<Thing, IThing>(scoped("a"))->getServiceId();
        // Before any provider it selects
        requesterB = dm.createServiceManager<Requester>(RequesterConfig{.injected = &injectedB, .removed = nullptr, .select = Select::where("scope", "b")})->getServiceId();
        // After the provider it selects, before the label was selected on
        dm.createServiceManager<Requester>(RequesterConfig{.injected = &injectedA, .removed = nullptr, .select = Select::where("scope", "a")});
        dm.createServiceManager<Requester>(RequesterConfig{.injected = &injectedAll, .removed = nullptr, .select = Select::where("scope", "a"), .flags = DependencyFlags::REQUIRED | DependencyFlags::ALLOW_MULTIPLE});
        dm.createServiceManager<Requester>(RequesterConfig{.injected = &injectedAny, .removed = nullptr, .select = Select{}});
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    onQueue(*queue, dm, [&]() {
        REQUIRE(injectedA == std::vector<ServiceIdType>{thingA});
        REQUIRE(injectedAll == std::vector<ServiceIdType>{thingA});
        REQUIRE(injectedB.empty());
        REQUIRE(stateOf(dm, requesterB) == ServiceState::INSTALLED);
        REQUIRE(injectedAny.size() == 1);
        thingB = dm.createServiceManager<Thing, IThing>(scoped("b"))->getServiceId();
        thingA2 = dm.createServiceManager<Thing, IThing>(scoped("a"))->getServiceId();
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(injectedB == std::vector<ServiceIdType>{thingB});
        REQUIRE(stateOf(dm, requesterB) == ServiceState::ACTIVE);
        // Takes one
        REQUIRE(injectedA == std::vector<ServiceIdType>{thingA});
        REQUIRE(injectedAll == std::vector<ServiceIdType>{thingA, thingA2});
        REQUIRE(injectedAny.size() == 1);
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("SelectTests: selecting a provider by id") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::vector<ServiceIdType> injected{};
    std::vector<ServiceIdType> injectedLater{};
    ServiceIdType second{};
    ServiceIdType third{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<Thing, IThing>(Properties{});
        second = dm.createServiceManager<Thing, IThing>(Properties{})->getServiceId();
        dm.createServiceManager<Requester>(RequesterConfig{.injected = &injected, .removed = nullptr, .select = Select::serviceId(second)});
        // Selects one that doesn't exist yet: the next one after this requester
        third = ServiceIdType{Ichor::v1::Detail::_serviceIdCounter.load(std::memory_order_relaxed) + 1};
        dm.createServiceManager<Requester>(RequesterConfig{.injected = &injectedLater, .removed = nullptr, .select = Select::serviceId(third)});
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    onQueue(*queue, dm, [&]() {
        REQUIRE(injected == std::vector<ServiceIdType>{second});
        REQUIRE(injectedLater.empty());
        REQUIRE(dm.createServiceManager<Thing, IThing>(Properties{})->getServiceId() == third);
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(injectedLater == std::vector<ServiceIdType>{third});
        REQUIRE(injected == std::vector<ServiceIdType>{second});
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("SelectTests: a provider fills the registration that selects it, and leaves that one when it goes") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::vector<ServiceIdType> injected{};
    std::vector<ServiceIdType> removed{};
    ServiceIdType requester{};
    ServiceIdType thingA{};
    ServiceIdType thingB{};
    ServiceIdType thingA2{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        // Requires one IThing of any scope and one of scope a. A first provider of scope a goes to the second, or the requester would wait
        // for another one of scope a while it has one.
        requester = dm.createServiceManager<Requester>(RequesterConfig{.injected = &injected, .removed = &removed, .select = Select::where("scope", "a"), .alsoUnselected = true})->getServiceId();
        thingA = dm.createServiceManager<Thing, IThing>(scoped("a"))->getServiceId();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    onQueue(*queue, dm, [&]() {
        REQUIRE(injected == std::vector<ServiceIdType>{thingA});
        REQUIRE(stateOf(dm, requester) == ServiceState::INSTALLED);
        thingB = dm.createServiceManager<Thing, IThing>(scoped("b"))->getServiceId();
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(injected == std::vector<ServiceIdType>{thingA, thingB});
        REQUIRE(stateOf(dm, requester) == ServiceState::ACTIVE);
        removeService(dm, thingA);
    });

    // The registration of scope a is the one that isn't filled anymore: another one of scope b doesn't start it, one of scope a does
    onQueue(*queue, dm, [&]() {
        REQUIRE(stateOf(dm, requester) == ServiceState::INSTALLED);
        REQUIRE(std::ranges::find(removed, thingA) != removed.end());
        dm.createServiceManager<Thing, IThing>(scoped("b"));
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(stateOf(dm, requester) == ServiceState::INSTALLED);
        thingA2 = dm.createServiceManager<Thing, IThing>(scoped("a"))->getServiceId();
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(injected.back() == thingA2);
        REQUIRE(stateOf(dm, requester) == ServiceState::ACTIVE);
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("SelectTests: the Filter of a provider still has to match") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::vector<ServiceIdType> injected{};
    ServiceIdType requester{};
    ServiceIdType allowed{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        requester = dm.createServiceManager<Requester>(RequesterConfig{.injected = &injected, .removed = nullptr, .select = Select::where("scope", "a")})->getServiceId();
        // Selected, but its filter only matches services with a label the requester doesn't have
        dm.createServiceManager<Thing, IThing>(scoped("a").filter(LabelFilterEntry<bool, false>{"Allowed", true}));
        // A property isn't a label
        dm.createServiceManager<Thing, IThing>(Properties{{"scope", Ichor::v1::make_any<std::string>("a")}});
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    onQueue(*queue, dm, [&]() {
        REQUIRE(injected.empty());
        REQUIRE(stateOf(dm, requester) == ServiceState::INSTALLED);
        auto const missing = dm.getMissingDependencies();
        REQUIRE(missing.size() == 1);
        REQUIRE(missing[0].service == requester);
        REQUIRE(missing[0].interfaceName == typeName<IThing>());
        REQUIRE(!missing[0].hasFactory);
        allowed = dm.createServiceManager<Thing, IThing>(scoped("a"))->getServiceId();
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(injected == std::vector<ServiceIdType>{allowed});
        REQUIRE(dm.getMissingDependencies().empty());
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}
