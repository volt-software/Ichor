// Services that declare their dependencies as a type, and what can be checked at compile time with that
#include "Common.h"
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/dependency_management/ServiceGraph.h>
#include <ichor/services/clock/ChronoClock.h>
#include <ichor/services/logging/CoutLogger.h>
#include <ichor/services/logging/LoggerFactory.h>
#include <ichor/services/metrics/EventStatisticsService.h>
#include <ichor/services/timer/TimerFactoryFactory.h>

using namespace Ichor;
using namespace Ichor::v1;

namespace {
    struct IA {
    protected:
        ~IA() = default;
    };
    struct IB {
    protected:
        ~IB() = default;
    };

    struct A final : public IA, public AdvancedService<A> {
        A() = default;
        ~A() final = default;
    };

    /// Counts what it has
    template <typename Declared>
    struct Counting final : public IB, public AdvancedService<Counting<Declared>> {
        using Dependencies = Declared;

        Counting() = default;
        ~Counting() final = default;

        uint32_t as{};
        uint32_t bs{};

    private:
        void addDependencyInstance(Ichor::ScopedServiceProxy<IA*>, IService &) {
            as++;
        }
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IA*>, IService &) {
            as--;
        }
        void addDependencyInstance(Ichor::ScopedServiceProxy<IB*>, IService &) {
            bs++;
        }
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IB*>, IService &) {
            bs--;
        }

        friend DependencyRegister;
    };

    /// Declares one, registers the other
    struct Both final : public AdvancedService<Both> {
        using Dependencies = Ichor::Dependencies<Required<IA>>;
        using RegisteredDependencies = Ichor::Dependencies<Required<IB>>;

        Both(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
            reg.registerDependency<IB>(this, DependencyFlags::REQUIRED);
        }
        ~Both() final = default;

        void addDependencyInstance(Ichor::ScopedServiceProxy<IA*>, IService &) {}
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IA*>, IService &) {}
        void addDependencyInstance(Ichor::ScopedServiceProxy<IB*>, IService &) {}
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IB*>, IService &) {}
    };

    struct Injected final {
        Injected(ScopedServiceProxy<IA>, IService *, DependencyManager *) {}
    };

    using RequiresA = Counting<Dependencies<Required<IA>>>;
    using RequiresB = Counting<Dependencies<Required<IB>>>;
    using Wants = Counting<Dependencies<Optional<IA>, Many<IB>>>;

    template <typename Fn>
    void onQueue(PriorityQueue &queue, DependencyManager &dm, Fn &&fn) {
        queue.pushEvent<RunFunctionEvent>(ServiceIdType{0}, std::forward<Fn>(fn));
        runForOrQueueEmpty(dm);
    }
}

// All there
static_assert(ServiceGraph<ServiceNode<A, IA>, ServiceNode<RequiresA>, ServiceNode<Both>, ServiceNode<Injected>, ServiceNode<RequiresA, IB>>::check());
// In any order
static_assert(ServiceGraph<ServiceNode<RequiresB>, ServiceNode<RequiresA, IB>, ServiceNode<A, IA>>::canStart());
// Missing one, also if only indirectly
static_assert(!ServiceGraph<ServiceNode<RequiresA>>::canStart());
static_assert(!ServiceGraph<ServiceNode<RequiresA, IB>, ServiceNode<RequiresB>>::canStart());
static_assert(!ServiceGraph<ServiceNode<A, IA>, ServiceNode<Both>>::canStart());
static_assert(!ServiceGraph<ServiceNode<Injected>>::canStart());
// Not created with the interface
static_assert(!ServiceGraph<ServiceNode<A>, ServiceNode<RequiresA>>::canStart());
// They don't have to be there
static_assert(ServiceGraph<ServiceNode<Wants>>::canStart());
// Requiring each other, unless there is another one
static_assert(!ServiceGraph<ServiceNode<RequiresA, IB>, ServiceNode<RequiresB, IA>>::canStart());
static_assert(ServiceGraph<ServiceNode<RequiresA, IB>, ServiceNode<RequiresB, IA>, ServiceNode<A, IA>>::canStart());
static_assert(ServiceGraph<ProvidedInterfaces<IA>, ServiceNode<RequiresA>>::canStart());
static_assert(ServiceGraph<>::canStart());

// With the services of Ichor, and their factories
using Program = ServiceGraph<
    ServiceNode<CoutFrameworkLogger, IFrameworkLogger>,
    ServiceNode<LoggerFactory<CoutLogger>, ILoggerFactory>,
    ServiceNode<TimerFactoryFactory>,
    ServiceNode<ChronoClock, IClock>,
    ServiceNode<EventStatisticsService, IEventStatisticsService>>;
static_assert(Program::check());
static_assert(!ServiceGraph<ServiceNode<LoggerFactory<CoutLogger>, ILoggerFactory>>::canStart());

TEST_CASE("ServiceGraphTests: problems and drawing") {
    REQUIRE(Program::problems().empty());

    using Broken = ServiceGraph<ServiceNode<RequiresA, IB>, ServiceNode<Wants>>;
    auto const problems = Broken::problems();
    REQUIRE(problems.find("IA, which no service that can start provides") != std::string::npos);
    REQUIRE(std::ranges::count(problems, '\n') == 1);

    using Small = ServiceGraph<ServiceNode<A, IA>, ServiceNode<RequiresA, IB>, ServiceNode<Wants>>;
    auto const drawn = Small::toMermaid();
    INFO(drawn);
    REQUIRE(drawn.starts_with("flowchart TD\n    s0["));
    auto const arrow = [](std::string_view from, std::string_view how, std::string_view interface, std::string_view to) {
        return fmt::format("    {} {}|\"{}\"| {}\n", from, how, interface, to);
    };
    REQUIRE(drawn.find(arrow("s1", "-->", typeName<IA>(), "s0")) != std::string::npos);
    REQUIRE(drawn.find(arrow("s2", "-.->", typeName<IA>(), "s0")) != std::string::npos);
    REQUIRE(drawn.find(arrow("s2", "-.->", typeName<IB>(), "s1")) != std::string::npos);
    // Names of templates
    REQUIRE(drawn.find("&lt;") != std::string::npos);
}

TEST_CASE("ServiceGraphTests: Ichor injects what a service declares") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    RequiresA *requiresA{};
    Wants *wants{};
    Counting<Dependencies<AtLeastOne<IA>>> *atLeastOne{};
    ServiceIdType both{};
    ServiceIdType a{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        auto const requiresASvc = dm.createServiceManager<RequiresA>();
        requiresA = requiresASvc.get();
        auto const wantsSvc = dm.createServiceManager<Wants>();
        wants = wantsSvc.get();
        auto const atLeastOneSvc = dm.createServiceManager<Counting<Dependencies<AtLeastOne<IA>>>>();
        atLeastOne = atLeastOneSvc.get();
        both = dm.createServiceManager<Both>()->getServiceId();
        queue->start(CaptureSigInt);
    });

    runForOrQueueEmpty(dm);

    onQueue(*queue, dm, [&]() {
        REQUIRE(!requiresA->isStarted());
        REQUIRE(!atLeastOne->isStarted());
        REQUIRE(wants->isStarted());
        a = dm.createServiceManager<A, IA>()->getServiceId();
        dm.createServiceManager<A, IA>();
    });
    onQueue(*queue, dm, [&]() {
        REQUIRE(requiresA->isStarted());
        REQUIRE(requiresA->as == 1);
        REQUIRE(wants->as == 1);
        REQUIRE(wants->bs == 0);
        REQUIRE(atLeastOne->as == 2);
        // It still misses the one it registered
        REQUIRE((*dm.getIService(both))->getServiceState() == ServiceState::INSTALLED);
        dm.createServiceManager<RequiresA, IB>();
        dm.createServiceManager<RequiresA, IB>();
        dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, a);
    });
    onQueue(*queue, dm, [&]() {
        REQUIRE((*dm.getIService(both))->getServiceState() == ServiceState::ACTIVE);
        REQUIRE(wants->bs == 2);
        REQUIRE(atLeastOne->as == 1);
        dm.getEventQueue().pushEvent<QuitEvent>(ServiceIdType{0});
    });

    t.join();
}
