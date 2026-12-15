#include <ichor/Assert.h>
#include <ichor/DependencyManager.h>
#include <ichor/coroutines/AsyncManualResetEvent.h>
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <cstdio>
#include <cstring>

// Not a Catch2 test, a failing assertion terminates the process. The AssertTests in test/CMakeLists.txt run this and check its output.

[[gnu::noinline]] static void failAlways(int value) {
    ICHOR_ASSERT_ALWAYS(value == 1, "value is {} instead of {}", value, 1);
}

[[gnu::noinline]] static void failHardened(int value) {
    ICHOR_ASSERT(value == 1, "value is {} instead of {}", value, 1);
}

namespace {
    Ichor::AsyncManualResetEvent gate;

    struct AboutEvent final : public Ichor::Event {
        AboutEvent(uint64_t _id, Ichor::ServiceIdType _originatingService, uint64_t _priority) noexcept : Ichor::Event(_id, _originatingService, _priority) {}
        ~AboutEvent() final = default;

        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr std::string_view get_name() const noexcept final {
            return NAME;
        }
        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr Ichor::NameHashType get_type() const noexcept final {
            return TYPE;
        }

        static constexpr Ichor::NameHashType TYPE = Ichor::typeNameHash<AboutEvent>();
        static constexpr std::string_view NAME = Ichor::typeName<AboutEvent>();
    };

    /// Handles every AboutEvent with a coroutine that waits on the gate: a coroutine of this service, about the service that pushed the event
    struct HandlingService final : public Ichor::AdvancedService<HandlingService> {
        HandlingService() = default;

        Ichor::AsyncGenerator<Ichor::IchorBehaviour> handleEvent(AboutEvent const &) {
            co_await gate;
            co_return {};
        }

        Ichor::Task<tl::expected<void, Ichor::StartError>> start() final {
            _handler = Ichor::GetThreadLocalManager().registerEventHandler<AboutEvent>(this, this);
            co_return {};
        }

        Ichor::Task<void> stop() final {
            _handler.reset();
            co_return;
        }

        Ichor::EventHandlerRegistration _handler{};
    };

    struct RemovedService final : public Ichor::AdvancedService<RemovedService> {
        RemovedService() = default;
    };

    /// Removes a service while a coroutine of another service waits on an event that the removed one pushed, which hardening has to catch
    void removeServiceWithCoroutineAboutIt() {
        Ichor::PriorityQueue queue;
        auto &dm = queue.getManager();
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<HandlingService>();
        auto const removedId = dm.createServiceManager<RemovedService>()->getServiceId();
        // After the services have started, each step after the previous one
        queue.pushPrioritisedEvent<Ichor::RunFunctionEvent>(Ichor::ServiceIdType{0}, Ichor::INTERNAL_EVENT_PRIORITY + 10, [&dm, removedId]() {
            auto &q = dm.getEventQueue();
            q.pushPrioritisedEvent<AboutEvent>(removedId, Ichor::INTERNAL_EVENT_PRIORITY);
            q.pushPrioritisedEvent<Ichor::StopServiceEvent>(Ichor::ServiceIdType{0}, Ichor::INTERNAL_EVENT_PRIORITY + 1, removedId, true);
            q.pushPrioritisedEvent<Ichor::RunFunctionEvent>(Ichor::ServiceIdType{0}, Ichor::INTERNAL_EVENT_PRIORITY + 2, [&q]() {
                gate.set();
                q.pushEvent<Ichor::QuitEvent>(Ichor::ServiceIdType{0});
            });
        });
        queue.start(Ichor::DoNotCaptureSigInt);
    }
}

int main(int argc, char **argv) {
    if(argc != 2) {
        std::puts("usage: AssertFailure always|hardened|removed-service");
        return 1;
    }

    // argc instead of a constant, so that the compiler can't see that the assertion fails
    if(std::strcmp(argv[1], "always") == 0) {
        failAlways(argc);
    } else if(std::strcmp(argv[1], "removed-service") == 0) {
        // The check logs with fmt::println and then terminates, which doesn't flush a buffered stdout
        std::setvbuf(stdout, nullptr, _IONBF, 0);
        removeServiceWithCoroutineAboutIt();
        if constexpr(!DO_INTERNAL_DEBUG && !DO_HARDENING) {
            std::puts("removing a service a coroutine is about isn't checked without hardening");
            return 0;
        }
    } else if(std::strcmp(argv[1], "hardened") == 0) {
        failHardened(argc);
        if constexpr(!DO_INTERNAL_DEBUG && !DO_HARDENING) {
            std::puts("ICHOR_ASSERT isn't checked without hardening");
            return 0;
        }
    }

    std::puts("not terminated");
    return 0;
}
