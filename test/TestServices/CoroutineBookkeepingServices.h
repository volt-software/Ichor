#pragma once

#include "UselessService.h"
#include <ichor/DependencyManager.h>
#include <ichor/coroutines/AsyncManualResetEvent.h>
#include <ichor/events/RunFunctionEvent.h>

extern std::unique_ptr<Ichor::AsyncManualResetEvent> testEvt;

namespace Ichor {
    /// Counts how often something asks for its type. Event::get_type() is declared [[gnu::const]], so the compiler may merge repeated calls
    /// on the same event in one function into one: the count is a lower bound. Looking through all parked coroutines asks every event once.
    struct TypeCountingEvent final : public Event {
        TypeCountingEvent(uint64_t _id, ServiceIdType _originatingService, uint64_t _priority) noexcept : Event(_id, _originatingService, _priority) {}
        ~TypeCountingEvent() final = default;

        [[nodiscard]] std::string_view get_name() const noexcept final {
            return NAME;
        }
        [[nodiscard]] NameHashType get_type() const noexcept final {
            getTypeCalls++;
            return TYPE;
        }

        static inline uint64_t getTypeCalls{};
        static constexpr NameHashType TYPE = typeNameHash<TypeCountingEvent>();
        static constexpr std::string_view NAME = typeName<TypeCountingEvent>();
    };

    /// Handles every TypeCountingEvent with a coroutine that waits on testEvt
    struct ParkingEventHandlerService final : public AdvancedService<ParkingEventHandlerService> {
        ParkingEventHandlerService() = default;
        ~ParkingEventHandlerService() final = default;

        AsyncGenerator<IchorBehaviour> handleEvent(TypeCountingEvent const &) {
            co_await *testEvt;
            co_return {};
        }

    private:
        Task<tl::expected<void, Ichor::StartError>> start() final {
            _handler = GetThreadLocalManager().registerEventHandler<TypeCountingEvent>(this, this);
            co_return {};
        }

        Task<void> stop() final {
            _handler.reset();
            co_return;
        }

        EventHandlerRegistration _handler{};
    };

    /// Has COROUTINES coroutines waiting on testEvt, so stopping it waits for all of them. Its required dependency going away stops it as well.
    struct CoroutinesAtQuitService final : public AdvancedService<CoroutinesAtQuitService> {
        static constexpr uint64_t COROUTINES = 10;

        CoroutinesAtQuitService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
            reg.registerDependency<IUselessService>(this, DependencyFlags::REQUIRED);
        }
        ~CoroutinesAtQuitService() final = default;

    private:
        Task<tl::expected<void, Ichor::StartError>> start() final {
            for(uint64_t i = 0; i < COROUTINES; i++) {
                GetThreadLocalEventQueue().pushEvent<RunFunctionEventAsync>(getServiceId(), []() -> AsyncGenerator<IchorBehaviour> {
                    co_await *testEvt;
                    co_return {};
                });
            }
            co_return {};
        }

        void addDependencyInstance(Ichor::ScopedServiceProxy<IUselessService*>, IService &) {
        }

        void removeDependencyInstance(Ichor::ScopedServiceProxy<IUselessService*>, IService&) {
        }

        friend DependencyRegister;
    };

    struct ICoalescingAsyncService {
        static constexpr uint64_t ROUNDS = 3;

        [[nodiscard]] virtual uint64_t getFinishedCoroutines() const noexcept = 0;
        [[nodiscard]] virtual uint64_t getFunctionsRun() const noexcept = 0;

    protected:
        ~ICoalescingAsyncService() = default;
    };

    /// Pushes ROUNDS coalesced RunFunctionEvents one after the other from two coroutines at once, which have to share one event per round.
    struct CoalescingAsyncService final : public ICoalescingAsyncService, public AdvancedService<CoalescingAsyncService> {
        CoalescingAsyncService(DependencyRegister &, Properties props) : AdvancedService(std::move(props)) {}
        ~CoalescingAsyncService() final = default;

        [[nodiscard]] uint64_t getFinishedCoroutines() const noexcept final {
            return finishedCoroutines;
        }

        [[nodiscard]] uint64_t getFunctionsRun() const noexcept final {
            return functionsRun;
        }

    private:
        Task<tl::expected<void, Ichor::StartError>> start() final {
            for(uint64_t i = 0; i < 2; i++) {
                GetThreadLocalEventQueue().pushEvent<RunFunctionEventAsync>(getServiceId(), [this]() -> AsyncGenerator<IchorBehaviour> {
                    for(uint64_t round = 0; round < ROUNDS; round++) {
                        // Resumed while the event of the previous round completes, which this push must not join. A lower priority than
                        // the RunFunctionEventAsyncs, so that both coroutines push before the first event is handled.
                        co_await GetThreadLocalManager().pushPrioritisedEventAsync<RunFunctionEvent>(getServiceId(), INTERNAL_EVENT_PRIORITY + 5, true, [this]() {
                            functionsRun++;
                        });
                    }
                    finishedCoroutines++;
                    co_return {};
                });
            }
            co_return {};
        }

        uint64_t finishedCoroutines{};
        uint64_t functionsRun{};
    };

    struct ICoalescingAfterOtherEventService {
        [[nodiscard]] virtual uint64_t getFunctionsRun() const noexcept = 0;
        [[nodiscard]] virtual uint64_t getFinishedCoroutines() const noexcept = 0;
        [[nodiscard]] virtual bool getCoalescedFunctionRan() const noexcept = 0;

    protected:
        ~ICoalescingAfterOtherEventService() = default;
    };

    /// Pushes two RunFunctionEvents without coalescing, the second with a lower priority. Once the first is done, pushes a coalesced one, which
    /// has to join the second instead of running its own function.
    struct CoalescingAfterOtherEventService final : public ICoalescingAfterOtherEventService, public AdvancedService<CoalescingAfterOtherEventService> {
        CoalescingAfterOtherEventService(DependencyRegister &, Properties props) : AdvancedService(std::move(props)) {}
        ~CoalescingAfterOtherEventService() final = default;

        [[nodiscard]] uint64_t getFunctionsRun() const noexcept final {
            return functionsRun;
        }

        [[nodiscard]] uint64_t getFinishedCoroutines() const noexcept final {
            return finishedCoroutines;
        }

        [[nodiscard]] bool getCoalescedFunctionRan() const noexcept final {
            return coalescedFunctionRan;
        }

    private:
        // Each step has its own priority, events with the same priority can be handled in any order: the first coroutine pushes the first
        // event, the second coroutine the second, the first event is handled and then the coalesced push is made, the second event is handled last.
        Task<tl::expected<void, Ichor::StartError>> start() final {
            auto &queue = GetThreadLocalEventQueue();
            queue.pushPrioritisedEvent<RunFunctionEventAsync>(getServiceId(), INTERNAL_EVENT_PRIORITY, [this]() -> AsyncGenerator<IchorBehaviour> {
                co_await GetThreadLocalManager().pushPrioritisedEventAsync<RunFunctionEvent>(getServiceId(), INTERNAL_EVENT_PRIORITY + 2, false, [this]() {
                    functionsRun++;
                });
                co_await GetThreadLocalManager().pushPrioritisedEventAsync<RunFunctionEvent>(getServiceId(), INTERNAL_EVENT_PRIORITY + 2, true, [this]() {
                    functionsRun++;
                    coalescedFunctionRan = true;
                });
                finishedCoroutines++;
                co_return {};
            });
            queue.pushPrioritisedEvent<RunFunctionEventAsync>(getServiceId(), INTERNAL_EVENT_PRIORITY + 1, [this]() -> AsyncGenerator<IchorBehaviour> {
                co_await GetThreadLocalManager().pushPrioritisedEventAsync<RunFunctionEvent>(getServiceId(), INTERNAL_EVENT_PRIORITY + 10, false, [this]() {
                    functionsRun++;
                });
                finishedCoroutines++;
                co_return {};
            });
            co_return {};
        }

        uint64_t finishedCoroutines{};
        uint64_t functionsRun{};
        bool coalescedFunctionRan{};
    };

    /// stop() waits for an event to be handled
    struct AwaitingStopService final : public AdvancedService<AwaitingStopService> {
        AwaitingStopService() = default;
        ~AwaitingStopService() final = default;

    private:
        Task<void> stop() final {
            co_await GetThreadLocalManager().pushPrioritisedEventAsync<RunFunctionEvent>(getServiceId(), INTERNAL_EVENT_PRIORITY, false, []() {});
            co_return;
        }
    };

    /// An event without handlers, only to be awaited
    struct OtherAwaitedEvent final : public Event {
        OtherAwaitedEvent(uint64_t _id, ServiceIdType _originatingService, uint64_t _priority) noexcept : Event(_id, _originatingService, _priority) {}
        ~OtherAwaitedEvent() final = default;

        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr std::string_view get_name() const noexcept final {
            return NAME;
        }
        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr NameHashType get_type() const noexcept final {
            return TYPE;
        }

        static constexpr NameHashType TYPE = typeNameHash<OtherAwaitedEvent>();
        static constexpr std::string_view NAME = typeName<OtherAwaitedEvent>();
    };

    struct ICoalescingPerServiceAndTypeService {
        [[nodiscard]] virtual uint64_t getFunctionsRun() const noexcept = 0;
        [[nodiscard]] virtual uint64_t getFinishedCoroutines() const noexcept = 0;

    protected:
        ~ICoalescingPerServiceAndTypeService() = default;
    };

    /// Pushes a coalesced RunFunctionEvent and a coalesced OtherAwaitedEvent at the same time, while other instances do the same. Neither may
    /// join an event of another service, or of another type.
    struct CoalescingPerServiceAndTypeService final : public ICoalescingPerServiceAndTypeService, public AdvancedService<CoalescingPerServiceAndTypeService> {
        CoalescingPerServiceAndTypeService() = default;
        ~CoalescingPerServiceAndTypeService() final = default;

        [[nodiscard]] uint64_t getFunctionsRun() const noexcept final {
            return functionsRun;
        }

        [[nodiscard]] uint64_t getFinishedCoroutines() const noexcept final {
            return finishedCoroutines;
        }

    private:
        // The pushes have a lower priority than the RunFunctionEventAsyncs, so that every instance pushes before any of the events is handled
        Task<tl::expected<void, Ichor::StartError>> start() final {
            auto &queue = GetThreadLocalEventQueue();
            queue.pushEvent<RunFunctionEventAsync>(getServiceId(), [this]() -> AsyncGenerator<IchorBehaviour> {
                co_await GetThreadLocalManager().pushPrioritisedEventAsync<RunFunctionEvent>(getServiceId(), INTERNAL_EVENT_PRIORITY + 5, true, [this]() {
                    functionsRun++;
                });
                finishedCoroutines++;
                co_return {};
            });
            queue.pushEvent<RunFunctionEventAsync>(getServiceId(), [this]() -> AsyncGenerator<IchorBehaviour> {
                co_await GetThreadLocalManager().pushPrioritisedEventAsync<OtherAwaitedEvent>(getServiceId(), INTERNAL_EVENT_PRIORITY + 5, true);
                finishedCoroutines++;
                co_return {};
            });
            co_return {};
        }

        uint64_t functionsRun{};
        uint64_t finishedCoroutines{};
    };

    struct IRequiresUselessService {
    };

    /// Stopped when its required IUselessService goes away
    struct RequiresUselessService final : public IRequiresUselessService, public AdvancedService<RequiresUselessService> {
        RequiresUselessService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
            reg.registerDependency<IUselessService>(this, DependencyFlags::REQUIRED);
        }
        ~RequiresUselessService() final = default;

    private:
        void addDependencyInstance(Ichor::ScopedServiceProxy<IUselessService*>, IService &) {
        }

        void removeDependencyInstance(Ichor::ScopedServiceProxy<IUselessService*>, IService&) {
        }

        friend DependencyRegister;
    };

    /// Lets a test wait for a service the way the lifecycle managers do, see ILifecycleManager::waitForService()
    struct LifecycleWaiting : public ILifecycleManager {
        using ILifecycleManager::waitForService;
    };
}
