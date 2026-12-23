// Factories (DependencyManager::registerFactory()) and services created for one service (DependencyManager::createServiceManagerFor())
#include "Common.h"
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/PropertyAccess.h>
#include <algorithm>

using namespace Ichor;
using namespace Ichor::v1;

namespace {
    struct IThing {
    protected:
        ~IThing() = default;
    };

    struct IMissing {
    protected:
        ~IMissing() = default;
    };

    /// Ichor's any doesn't hold pointers. Passed with make_unformattable_any.
    struct IdsRef {
        std::vector<ServiceIdType> *ids;
    };

    struct Thing final : public IThing, public AdvancedService<Thing> {
        explicit Thing(Properties props) : AdvancedService(std::move(props)) {}
        ~Thing() final = default;
    };

    /// Never starts: nothing provides what it requires
    struct StuckThing final : public IThing, public AdvancedService<StuckThing> {
        StuckThing(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
            reg.registerDependency<IMissing>(this, DependencyFlags::REQUIRED);
        }
        ~StuckThing() final = default;

    private:
        void addDependencyInstance(Ichor::ScopedServiceProxy<IMissing*>, IService&) {}
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IMissing*>, IService&) {}

        friend DependencyRegister;
    };

    /// Requires one IThing, requested with its own properties (such as a scope), and records which ones it gets in "Injected"
    struct Requester final : public AdvancedService<Requester> {
        Requester(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)), _injected(getProperty<IdsRef>(getProperties(), "Injected").ids) {
            reg.registerDependency<IThing>(this, DependencyFlags::REQUIRED, getProperties());
        }
        ~Requester() final = default;

    private:
        void addDependencyInstance(Ichor::ScopedServiceProxy<IThing*>, IService &isvc) {
            _injected->push_back(isvc.getServiceId());
        }
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IThing*>, IService&) {}

        friend DependencyRegister;

        std::vector<ServiceIdType> *_injected;
    };

    /// A Thing (or with "Stuck", a StuckThing) for every requester, or with "Keyed" one per "scope" of the request, declining requests
    /// without a scope. Records what it created in "Created".
    struct ThingFactory final : public AdvancedService<ThingFactory> {
        explicit ThingFactory(Properties props) : AdvancedService(std::move(props)), _created(getProperty<IdsRef>(getProperties(), "Created").ids),
            _stuck(getPropertyOr<bool>(getProperties(), "Stuck", false)), _keyed(getPropertyOr<bool>(getProperties(), "Keyed", false)) {}
        ~ThingFactory() final = default;

    private:
        Task<tl::expected<void, Ichor::StartError>> start() final {
            if(_keyed) {
                _registration = GetThreadLocalManager().registerFactory<IThing>(&_keyedImpl, this);
            } else {
                _registration = GetThreadLocalManager().registerFactory<IThing>(this, this);
            }
            co_return {};
        }

        Task<void> stop() final {
            _registration.reset();
            co_return;
        }

        tl::optional<ServiceIdType> createFor(v1::AlwaysNull<IThing*>, FactoryRequest const &req) {
            ServiceIdType id = _stuck ?
                GetThreadLocalManager().createServiceManager<StuckThing, IThing>(Properties{}, req.priority)->getServiceId() :
                GetThreadLocalManager().createServiceManager<Thing, IThing>(Properties{}, req.priority)->getServiceId();
            _created->push_back(id);
            return id;
        }

        void createdServiceLost(v1::AlwaysNull<IThing*>, FactoryRequest const &) {
            // Ask again for those without one
            GetThreadLocalEventQueue().pushEvent<AddTrackerEvent>(getServiceId(), typeNameHash<IThing>());
        }

        struct Keyed final {
            tl::optional<std::string> factoryKey(v1::AlwaysNull<IThing*>, FactoryRequest const &req) {
                std::string const *scope = req.properties ? findProperty<std::string>(*req.properties.value(), "scope") : nullptr;
                if(scope == nullptr) {
                    return {};
                }
                return *scope;
            }

            tl::optional<ServiceIdType> createFor(v1::AlwaysNull<IThing*> thing, FactoryRequest const &req) {
                return factory->createFor(thing, req);
            }

            ThingFactory *factory;
        };

        friend DependencyManager;

        std::vector<ServiceIdType> *_created;
        bool _stuck;
        bool _keyed;
        Keyed _keyedImpl{this};
        DependencyTrackerRegistration _registration{};
    };

    Properties requesterProps(std::vector<ServiceIdType> &injected, tl::optional<std::string> scope = {}) {
        Properties props{};
        props.emplace("Injected", Ichor::v1::make_unformattable_any<IdsRef>(IdsRef{&injected}));
        if(scope) {
            props.emplace("scope", Ichor::v1::make_any<std::string>(*scope));
        }
        return props;
    }

    Properties factoryProps(std::vector<ServiceIdType> &created, bool keyed = false, bool stuck = false) {
        Properties props{};
        props.emplace("Created", Ichor::v1::make_unformattable_any<IdsRef>(IdsRef{&created}));
        props.emplace("Keyed", Ichor::v1::make_any<bool>(keyed));
        props.emplace("Stuck", Ichor::v1::make_any<bool>(stuck));
        return props;
    }

    /// Runs fn on the queue's thread, then waits until the queue is empty
    template <typename Fn>
    void onQueue(PriorityQueue &queue, DependencyManager &dm, Fn &&fn) {
        queue.pushEvent<RunFunctionEvent>(ServiceIdType{0}, std::forward<Fn>(fn));
        runForOrQueueEmpty(dm);
    }

    bool exists(DependencyManager &dm, ServiceIdType svcId) {
        auto const svcs = dm.getAllServices();
        return svcs.find(svcId) != svcs.end();
    }

    /// UNINSTALLED when it doesn't exist (anymore)
    ServiceState stateOf(DependencyManager &dm, ServiceIdType svcId) {
        auto const svcs = dm.getAllServices();
        auto const svc = svcs.find(svcId);
        return svc == svcs.end() ? ServiceState::UNINSTALLED : svc->second->getServiceState();
    }

    void removeService(DependencyManager &dm, ServiceIdType svcId) {
        dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, svcId, true);
    }
}

TEST_CASE("FactoryTests: a factory creates a service for every requester, only offered to it and removed together with it") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::vector<ServiceIdType> created{};
    std::vector<ServiceIdType> injected1{};
    std::vector<ServiceIdType> injected2{};
    std::vector<ServiceIdType> injected3{};
    ServiceIdType requester1{};
    ServiceIdType requester2{};
    ServiceIdType factoryId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        // Before the factory: it gets their requests when it registers
        requester1 = dm.createServiceManager<Requester>(requesterProps(injected1))->getServiceId();
        requester2 = dm.createServiceManager<Requester>(requesterProps(injected2))->getServiceId();
        factoryId = dm.createServiceManager<ThingFactory>(factoryProps(created))->getServiceId();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    onQueue(*queue, dm, [&]() {
        REQUIRE(created.size() == 2);
        REQUIRE(injected1.size() == 1);
        REQUIRE(injected2.size() == 1);
        REQUIRE(injected1 != injected2);
        REQUIRE(std::ranges::is_permutation(std::vector<ServiceIdType>{injected1[0], injected2[0]}, created));
        REQUIRE(dm.getServicesCreatedBy(factoryId) == created);
        REQUIRE(stateOf(dm, requester1) == ServiceState::ACTIVE);
        REQUIRE(stateOf(dm, requester2) == ServiceState::ACTIVE);

        // After the factory: it gets its request when it is created
        dm.createServiceManager<Requester>(requesterProps(injected3));
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(created.size() == 3);
        REQUIRE(injected3 == std::vector<ServiceIdType>{created[2]});
        REQUIRE(injected1.size() == 1);
        REQUIRE(injected2.size() == 1);
        removeService(dm, requester1);
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(!exists(dm, requester1));
        REQUIRE(!exists(dm, injected1[0]));
        REQUIRE(exists(dm, injected2[0]));
        REQUIRE(exists(dm, created[2]));
        REQUIRE(dm.getServicesCreatedBy(factoryId) == std::vector<ServiceIdType>{injected2[0], created[2]});
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("FactoryTests: requests with the same key share one service, removed once its last requester is removed") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::vector<ServiceIdType> created{};
    std::vector<ServiceIdType> injectedA1{};
    std::vector<ServiceIdType> injectedA2{};
    std::vector<ServiceIdType> injectedA3{};
    std::vector<ServiceIdType> injectedA4{};
    std::vector<ServiceIdType> injectedB{};
    std::vector<ServiceIdType> injectedNone{};
    ServiceIdType requesterA1{};
    ServiceIdType requesterA2{};
    ServiceIdType requesterA3{};
    ServiceIdType requesterNone{};
    ServiceIdType factoryId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        factoryId = dm.createServiceManager<ThingFactory>(factoryProps(created, true))->getServiceId();
        requesterA1 = dm.createServiceManager<Requester>(requesterProps(injectedA1, "a"))->getServiceId();
        requesterA2 = dm.createServiceManager<Requester>(requesterProps(injectedA2, "a"))->getServiceId();
        dm.createServiceManager<Requester>(requesterProps(injectedB, "b"));
        // The factory declines a request without a scope
        requesterNone = dm.createServiceManager<Requester>(requesterProps(injectedNone))->getServiceId();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    ServiceIdType thingA{};
    onQueue(*queue, dm, [&]() {
        REQUIRE(created.size() == 2);
        REQUIRE(injectedA1.size() == 1);
        thingA = injectedA1[0];
        REQUIRE(injectedA2 == std::vector<ServiceIdType>{thingA});
        REQUIRE(injectedB.size() == 1);
        REQUIRE(injectedB[0] != thingA);
        REQUIRE(injectedNone.empty());
        REQUIRE(stateOf(dm, requesterNone) == ServiceState::INSTALLED);
        // There is a factory, it declined
        auto const missing = dm.getMissingDependencies();
        REQUIRE(missing.size() == 1);
        REQUIRE(missing[0].service == requesterNone);
        REQUIRE(missing[0].hasFactory);

        // Gets the active one of its scope right away
        requesterA3 = dm.createServiceManager<Requester>(requesterProps(injectedA3, "a"))->getServiceId();
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(created.size() == 2);
        REQUIRE(injectedA3 == std::vector<ServiceIdType>{thingA});
        REQUIRE(stateOf(dm, requesterA3) == ServiceState::ACTIVE);
        removeService(dm, requesterA1);
        removeService(dm, requesterA2);
    });

    onQueue(*queue, dm, [&]() {
        // requesterA3 still has it
        REQUIRE(exists(dm, thingA));
        REQUIRE(stateOf(dm, requesterA3) == ServiceState::ACTIVE);
        removeService(dm, requesterA3);
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(!exists(dm, thingA));
        REQUIRE(exists(dm, injectedB[0]));
        REQUIRE(dm.getServicesCreatedBy(factoryId) == injectedB);

        // The scope gets a new one
        dm.createServiceManager<Requester>(requesterProps(injectedA4, "a"));
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(created.size() == 3);
        REQUIRE(injectedA4 == std::vector<ServiceIdType>{created[2]});
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("FactoryTests: a factory is told about a service that removes itself, and can replace it") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::vector<ServiceIdType> created{};
    std::vector<ServiceIdType> injected1{};
    std::vector<ServiceIdType> injected2{};
    ServiceIdType requester1{};
    ServiceIdType requester2{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<ThingFactory>(factoryProps(created));
        requester1 = dm.createServiceManager<Requester>(requesterProps(injected1))->getServiceId();
        requester2 = dm.createServiceManager<Requester>(requesterProps(injected2))->getServiceId();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    onQueue(*queue, dm, [&]() {
        REQUIRE(created.size() == 2);
        dm.getEventQueue().pushEvent<StopServiceEvent>(injected1[0], injected1[0], true);
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(created.size() == 3);
        REQUIRE(injected1 == std::vector<ServiceIdType>{injected1[0], created[2]});
        REQUIRE(stateOf(dm, requester1) == ServiceState::ACTIVE);
        REQUIRE(injected2.size() == 1);
        // By another service: that is meant to go away
        removeService(dm, injected2[0]);
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(created.size() == 3);
        REQUIRE(stateOf(dm, requester2) == ServiceState::INSTALLED);
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("FactoryTests: a removed service of a factory gets replaced for the next request with its key") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::vector<ServiceIdType> created{};
    std::vector<ServiceIdType> injected1{};
    std::vector<ServiceIdType> injected2{};
    ServiceIdType requester1{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<ThingFactory>(factoryProps(created, true));
        requester1 = dm.createServiceManager<Requester>(requesterProps(injected1, "a"))->getServiceId();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    onQueue(*queue, dm, [&]() {
        REQUIRE(created.size() == 1);
        REQUIRE(injected1 == created);
        // Not by the factory or by losing its requesters
        removeService(dm, created[0]);
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(!exists(dm, created[0]));
        // It required it
        REQUIRE(stateOf(dm, requester1) == ServiceState::INSTALLED);
        dm.createServiceManager<Requester>(requesterProps(injected2, "a"));
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(created.size() == 2);
        REQUIRE(injected2 == std::vector<ServiceIdType>{created[1]});
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("FactoryTests: the services of a factory are removed when it stops, and created again when it starts again") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::vector<ServiceIdType> created{};
    std::vector<ServiceIdType> injected1{};
    std::vector<ServiceIdType> injected2{};
    ServiceIdType requester1{};
    ServiceIdType requester2{};
    ServiceIdType factoryId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        factoryId = dm.createServiceManager<ThingFactory>(factoryProps(created))->getServiceId();
        requester1 = dm.createServiceManager<Requester>(requesterProps(injected1))->getServiceId();
        requester2 = dm.createServiceManager<Requester>(requesterProps(injected2))->getServiceId();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    onQueue(*queue, dm, [&]() {
        REQUIRE(created.size() == 2);
        dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, factoryId);
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(stateOf(dm, factoryId) == ServiceState::INSTALLED);
        REQUIRE(!exists(dm, created[0]));
        REQUIRE(!exists(dm, created[1]));
        REQUIRE(dm.getServicesCreatedBy(factoryId).empty());
        // They required them
        REQUIRE(stateOf(dm, requester1) == ServiceState::INSTALLED);
        REQUIRE(stateOf(dm, requester2) == ServiceState::INSTALLED);
        dm.getEventQueue().pushEvent<StartServiceEvent>(ServiceIdType{0}, factoryId);
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(created.size() == 4);
        REQUIRE(injected1.size() == 2);
        REQUIRE(injected2.size() == 2);
        REQUIRE(std::ranges::is_permutation(std::vector<ServiceIdType>{injected1[1], injected2[1]}, std::vector<ServiceIdType>{created[2], created[3]}));
        REQUIRE(stateOf(dm, requester1) == ServiceState::ACTIVE);
        REQUIRE(stateOf(dm, requester2) == ServiceState::ACTIVE);
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("FactoryTests: a service of a factory that never started is removed with its requester") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::vector<ServiceIdType> created{};
    std::vector<ServiceIdType> injected{};
    ServiceIdType requester{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<ThingFactory>(factoryProps(created, false, true));
        requester = dm.createServiceManager<Requester>(requesterProps(injected))->getServiceId();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    onQueue(*queue, dm, [&]() {
        REQUIRE(created.size() == 1);
        REQUIRE(stateOf(dm, created[0]) == ServiceState::INSTALLED);
        REQUIRE(injected.empty());
        // It never started either
        REQUIRE(stateOf(dm, requester) == ServiceState::INSTALLED);
        dm.getEventQueue().pushEvent<RemoveServiceEvent>(ServiceIdType{0}, requester);
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(!exists(dm, requester));
        // Stopping a service that never started doesn't remove it
        REQUIRE(!exists(dm, created[0]));
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}

TEST_CASE("FactoryTests: a service created for another one is only offered to it and removed together with it") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::vector<ServiceIdType> injected{};
    std::vector<ServiceIdType> injectedOther{};
    ServiceIdType requester{};
    ServiceIdType other{};
    ServiceIdType thing{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        requester = dm.createServiceManager<Requester>(requesterProps(injected))->getServiceId();
        other = dm.createServiceManager<Requester>(requesterProps(injectedOther))->getServiceId();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    onQueue(*queue, dm, [&]() {
        thing = dm.createServiceManagerFor<Thing, IThing>(requester, Properties{})->getServiceId();
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(injected == std::vector<ServiceIdType>{thing});
        REQUIRE(injectedOther.empty());
        REQUIRE(stateOf(dm, other) == ServiceState::INSTALLED);
        removeService(dm, requester);
    });

    onQueue(*queue, dm, [&]() {
        REQUIRE(!exists(dm, requester));
        REQUIRE(!exists(dm, thing));
        REQUIRE(injectedOther.empty());
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}
