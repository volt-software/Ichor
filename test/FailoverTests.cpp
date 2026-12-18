// A dependency that takes one provider gets another active one when its provider goes away
#include "Common.h"
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/coroutines/AsyncManualResetEvent.h>
#include <ichor/Filter.h>
#include <catch2/generators/catch_generators.hpp>

using namespace Ichor;
using namespace Ichor::v1;
using namespace std::string_literals;

namespace {
    struct IProvider {
    protected:
        ~IProvider() = default;
    };

    struct Provider final : public IProvider, public AdvancedService<Provider> {
        Provider() = default;
        ~Provider() final = default;
    };

    struct Record final {
        std::vector<ServiceIdType> injected;
        std::vector<ServiceIdType> removed;
        ServiceIdType current{}; // what a service with one pointer to its provider would use
        uint32_t started{};
        uint32_t stopped{};
    };

    struct DependentConfig final {
        Record *record;
        DependencyFlags flags{DependencyFlags::REQUIRED};
        Select select{};
        /// stop() waits for this
        AsyncManualResetEvent *stopWaitsFor{};
    };

    struct IDependent {
    protected:
        ~IDependent() = default;
    };

    struct Dependent final : public IDependent, public AdvancedService<Dependent> {
        using Config = DependentConfig;

        Dependent(DependencyRegister &reg, Properties props, Config config) : AdvancedService(std::move(props)), _record(config.record), _stopWaitsFor(config.stopWaitsFor) {
            reg.registerDependency<IProvider>(this, config.flags, std::move(config.select));
        }
        ~Dependent() final = default;

    private:
        Task<tl::expected<void, StartError>> start() final {
            _record->started++;
            co_return {};
        }
        Task<void> stop() final {
            if(_stopWaitsFor != nullptr) {
                co_await *_stopWaitsFor;
            }
            _record->stopped++;
            co_return;
        }

        void addDependencyInstance(Ichor::ScopedServiceProxy<IProvider*>, IService &isvc) {
            _record->injected.push_back(isvc.getServiceId());
            _record->current = isvc.getServiceId();
        }
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IProvider*>, IService &isvc) {
            _record->removed.push_back(isvc.getServiceId());
            _record->current = ServiceIdType{0};
        }

        friend DependencyRegister;

        Record *_record;
        AsyncManualResetEvent *_stopWaitsFor;
    };

    struct DownstreamConfig final {
        AsyncManualResetEvent *stopWaitsFor;
    };

    /// Requires the dependent, which can't stop before this has
    struct Downstream final : public AdvancedService<Downstream> {
        using Config = DownstreamConfig;

        Downstream(DependencyRegister &reg, Properties props, Config config) : AdvancedService(std::move(props)), _stopWaitsFor(config.stopWaitsFor) {
            reg.registerDependency<IDependent>(this, DependencyFlags::REQUIRED);
        }
        ~Downstream() final = default;

    private:
        Task<void> stop() final {
            co_await *_stopWaitsFor;
            co_return;
        }

        void addDependencyInstance(Ichor::ScopedServiceProxy<IDependent*>, IService &) {}
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IDependent*>, IService &) {}

        friend DependencyRegister;

        AsyncManualResetEvent *_stopWaitsFor;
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

    void stopService(DependencyManager &dm, ServiceIdType svcId, bool remove = false) {
        dm.getEventQueue().pushEvent<StopServiceEvent>(ServiceIdType{0}, svcId, remove);
    }

    void startService(DependencyManager &dm, ServiceIdType svcId) {
        dm.getEventQueue().pushEvent<StartServiceEvent>(ServiceIdType{0}, svcId);
    }

    using Ids = std::vector<ServiceIdType>;

    /// Two providers and a dependent, which has one of the providers injected once the constructor returns
    struct Fixture final {
        explicit Fixture(DependentConfig config, ServiceMeta firstMeta = {}, ServiceMeta secondMeta = {}) {
            config.record = &record;
            thread = std::thread([this, config = std::move(config), firstMeta = std::move(firstMeta), secondMeta = std::move(secondMeta)]() mutable {
                Ichor::v1::Detail::_local_dm = &dm;
                dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
                first = dm.createServiceManager<Provider, IProvider>(std::move(firstMeta))->getServiceId();
                second = dm.createServiceManager<Provider, IProvider>(std::move(secondMeta))->getServiceId();
                dependent = dm.createServiceManager<Dependent, IDependent>(std::move(config))->getServiceId();
                queue->start(CaptureSigInt);
            });
            runForOrQueueEmpty(dm);
            onQueue(*queue, dm, [this]() {
                REQUIRE(record.injected.size() == 1);
                provider = record.injected[0];
                standby = provider == first ? second : first;
                REQUIRE(stateOf(dm, dependent) == ServiceState::ACTIVE);
                REQUIRE(stateOf(dm, standby) == ServiceState::ACTIVE);
            });
        }

        void run(std::function<void()> fn) {
            onQueue(*queue, dm, std::move(fn));
        }

        void quit() {
            queue->pushEvent<QuitEvent>(ServiceIdType{0});
            thread.join();
        }

        std::unique_ptr<PriorityQueue> queue{std::make_unique<PriorityQueue>()};
        DependencyManager &dm{queue->getManager()};
        std::thread thread;
        Record record;
        ServiceIdType first{};
        ServiceIdType second{};
        ServiceIdType dependent{};
        ServiceIdType provider{}; // the injected one
        ServiceIdType standby{};
    };
}

TEST_CASE("FailoverTests: a required provider going away restarts the service with another one") {
    bool const removeProvider = GENERATE(false, true);
    Fixture f{DependentConfig{}};

    f.run([&]() { stopService(f.dm, f.provider, removeProvider); });
    f.run([&]() {
        REQUIRE(f.record.injected == Ids{f.provider, f.standby});
        REQUIRE(f.record.removed == Ids{f.provider});
        REQUIRE(f.record.stopped == 1);
        REQUIRE(f.record.started == 2);
        REQUIRE(stateOf(f.dm, f.dependent) == ServiceState::ACTIVE);
        REQUIRE(stateOf(f.dm, f.provider) == (removeProvider ? ServiceState::UNINSTALLED : ServiceState::INSTALLED));
        // The dependent is known to its new provider: this stops it as well, and now there is none left
        stopService(f.dm, f.standby);
    });
    f.run([&]() {
        REQUIRE(f.record.removed == Ids{f.provider, f.standby});
        REQUIRE(f.record.injected.size() == 2);
        REQUIRE(stateOf(f.dm, f.dependent) == ServiceState::INSTALLED);
        startService(f.dm, f.standby);
    });
    f.run([&]() {
        REQUIRE(f.record.injected == Ids{f.provider, f.standby, f.standby});
        REQUIRE(stateOf(f.dm, f.dependent) == ServiceState::ACTIVE);
    });

    f.quit();
}

TEST_CASE("FailoverTests: an optional provider going away is replaced without stopping the service") {
    Fixture f{DependentConfig{.record = nullptr, .flags = DependencyFlags::NONE}};

    f.run([&]() { stopService(f.dm, f.provider); });
    f.run([&]() {
        REQUIRE(f.record.injected == Ids{f.provider, f.standby});
        REQUIRE(f.record.removed == Ids{f.provider});
        REQUIRE(f.record.stopped == 0);
        REQUIRE(f.record.started == 1);
        REQUIRE(stateOf(f.dm, f.dependent) == ServiceState::ACTIVE);
    });

    f.quit();
}

TEST_CASE("FailoverTests: a service whose stop() suspends gets another provider once it has stopped") {
    AsyncManualResetEvent stopMayFinish{};
    Fixture f{DependentConfig{.record = nullptr, .stopWaitsFor = &stopMayFinish}};

    f.run([&]() { stopService(f.dm, f.provider); });
    f.run([&]() {
        REQUIRE(f.record.injected == Ids{f.provider});
        REQUIRE(stateOf(f.dm, f.dependent) == ServiceState::STOPPING);
        stopMayFinish.set();
    });
    f.run([&]() {
        REQUIRE(f.record.injected == Ids{f.provider, f.standby});
        REQUIRE(f.record.removed == Ids{f.provider});
        REQUIRE(f.record.stopped == 1);
        REQUIRE(f.record.started == 2);
        REQUIRE(stateOf(f.dm, f.dependent) == ServiceState::ACTIVE);
        REQUIRE(stateOf(f.dm, f.provider) == ServiceState::INSTALLED);
    });

    f.quit();
}

TEST_CASE("FailoverTests: a provider that comes online while the previous one is going away is injected after that one is removed") {
    AsyncManualResetEvent stopMayFinish{};
    Fixture f{DependentConfig{.record = nullptr, .stopWaitsFor = &stopMayFinish}};

    f.run([&]() { stopService(f.dm, f.standby); });
    f.run([&]() { stopService(f.dm, f.provider); });
    f.run([&]() {
        REQUIRE(stateOf(f.dm, f.dependent) == ServiceState::STOPPING);
        REQUIRE(stateOf(f.dm, f.standby) == ServiceState::INSTALLED);
        startService(f.dm, f.standby);
    });
    f.run([&]() {
        REQUIRE(stateOf(f.dm, f.standby) == ServiceState::ACTIVE);
        REQUIRE(f.record.injected == Ids{f.provider});
        stopMayFinish.set();
    });
    f.run([&]() {
        REQUIRE(f.record.injected == Ids{f.provider, f.standby});
        REQUIRE(f.record.removed == Ids{f.provider});
        REQUIRE(f.record.current == f.standby);
        REQUIRE(stateOf(f.dm, f.dependent) == ServiceState::ACTIVE);
    });

    f.quit();
}

TEST_CASE("FailoverTests: a manually stopped service gets another provider, but isn't started") {
    Fixture f{DependentConfig{}};

    f.run([&]() { stopService(f.dm, f.dependent); });
    f.run([&]() {
        REQUIRE(stateOf(f.dm, f.dependent) == ServiceState::INSTALLED);
        stopService(f.dm, f.provider);
    });
    f.run([&]() {
        REQUIRE(f.record.injected == Ids{f.provider, f.standby});
        REQUIRE(stateOf(f.dm, f.dependent) == ServiceState::INSTALLED);
        REQUIRE(f.record.started == 1);
        startService(f.dm, f.dependent);
    });
    f.run([&]() {
        REQUIRE(stateOf(f.dm, f.dependent) == ServiceState::ACTIVE);
        REQUIRE(f.record.started == 2);
    });

    f.quit();
}

TEST_CASE("FailoverTests: an optional provider that goes away while the service waits for its dependents to stop is replaced after it stopped") {
    AsyncManualResetEvent downstreamMayStop{};
    Fixture f{DependentConfig{.record = nullptr, .flags = DependencyFlags::NONE}};

    f.run([&]() { f.dm.createServiceManager<Downstream>(DownstreamConfig{&downstreamMayStop}); });
    f.run([&]() { stopService(f.dm, f.dependent); });
    f.run([&]() {
        REQUIRE(stateOf(f.dm, f.dependent) == ServiceState::UNINJECTING);
        stopService(f.dm, f.provider);
    });
    f.run([&]() {
        REQUIRE(f.record.removed == Ids{f.provider});
        REQUIRE(f.record.injected == Ids{f.provider});
        downstreamMayStop.set();
    });
    f.run([&]() {
        REQUIRE(stateOf(f.dm, f.dependent) == ServiceState::INSTALLED);
        REQUIRE(f.record.injected == Ids{f.provider, f.standby});
        REQUIRE(f.record.current == f.standby);
    });

    f.quit();
}

TEST_CASE("FailoverTests: stopping both providers at once doesn't start the service in between") {
    Fixture f{DependentConfig{}};

    f.run([&]() {
        stopService(f.dm, f.provider);
        stopService(f.dm, f.standby);
    });
    f.run([&]() {
        REQUIRE(f.record.injected == Ids{f.provider});
        REQUIRE(f.record.started == 1);
        REQUIRE(stateOf(f.dm, f.dependent) == ServiceState::INSTALLED);
    });

    f.quit();
}

TEST_CASE("FailoverTests: only providers the service selects, and whose Filter accepts it, replace its provider") {
    SECTION("Select") {
        Fixture f{DependentConfig{.record = nullptr, .select = Select::where("scope", "a")}, scoped("a"), scoped("b")};
        REQUIRE(f.provider == f.first);

        f.run([&]() { stopService(f.dm, f.provider); });
        f.run([&]() {
            REQUIRE(f.record.injected == Ids{f.first});
            REQUIRE(stateOf(f.dm, f.dependent) == ServiceState::INSTALLED);
        });

        f.quit();
    }

    SECTION("Filter") {
        Fixture f{DependentConfig{}, {}, ServiceMeta{}.filter(ServiceIdFilterEntry{ServiceIdType{1'000'000}})};
        REQUIRE(f.provider == f.first);

        f.run([&]() { stopService(f.dm, f.provider); });
        f.run([&]() {
            REQUIRE(f.record.injected == Ids{f.first});
            REQUIRE(stateOf(f.dm, f.dependent) == ServiceState::INSTALLED);
        });

        f.quit();
    }
}

TEST_CASE("FailoverTests: the provider with the highest rank is chosen") {
    ServiceIdType low{};
    ServiceIdType high{};
    Fixture f{DependentConfig{}};
    f.run([&]() {
        low = f.dm.createServiceManager<Provider, IProvider>(ServiceMeta{}.rank(-1))->getServiceId();
        high = f.dm.createServiceManager<Provider, IProvider>(ServiceMeta{}.rank(1))->getServiceId();
    });
    // It keeps the one it has
    f.run([&]() {
        REQUIRE(f.record.injected == Ids{f.provider});
        stopService(f.dm, f.provider);
    });
    f.run([&]() {
        REQUIRE(f.record.injected == Ids{f.provider, high});
        stopService(f.dm, high);
    });
    f.run([&]() {
        REQUIRE(f.record.injected == Ids{f.provider, high, f.standby});
        stopService(f.dm, f.standby);
    });
    f.run([&]() {
        REQUIRE(f.record.injected == Ids{f.provider, high, f.standby, low});
        REQUIRE(stateOf(f.dm, f.dependent) == ServiceState::ACTIVE);
    });

    f.quit();
}
