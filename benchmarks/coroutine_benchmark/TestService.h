#pragma once

#include <ichor/services/logging/Logger.h>
#include <ichor/dependency_management/AdvancedService.h>
#include <ichor/dependency_management/DependencyRegister.h>
#include <ichor/event_queues/IEventQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/coroutines/AsyncAutoResetEvent.h>
#include <ichor/ScopedServiceProxy.h>

#if defined(ICHOR_ENABLE_INTERNAL_DEBUGGING) || (defined(ICHOR_BUILDING_DEBUG) && (defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || defined(_GLIBCXX_DEBUG)))
constexpr uint32_t EVENT_COUNT = 100;
#elif defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || defined(ICHOR_BUILDING_DEBUG)
constexpr uint32_t EVENT_COUNT = 500'000;
#else
constexpr uint32_t EVENT_COUNT = 5'000'000;
#endif

using namespace Ichor;
using namespace Ichor::v1;

struct UselessEvent final : public Event {
    constexpr explicit UselessEvent(uint64_t _id, ServiceIdType _originatingService, uint64_t _priority) noexcept :
            Event(_id, _originatingService, _priority) {}
    constexpr ~UselessEvent() final = default;

    [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr std::string_view get_name() const noexcept final {
        return NAME;
    }
    [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr NameHashType get_type() const noexcept final {
        return TYPE;
    }

    static constexpr NameHashType TYPE = typeNameHash<UselessEvent>();
    static constexpr std::string_view NAME = typeName<UselessEvent>();
};

class TestService final : public AdvancedService<TestService> {
public:
    TestService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
        reg.registerDependency<ILogger>(this, DependencyFlags::REQUIRED);
        reg.registerDependency<IEventQueue>(this, DependencyFlags::REQUIRED);
    }
    ~TestService() final = default;

private:
    Task<tl::expected<void, Ichor::StartError>> start() final {
        auto const generatorProp = getProperties().find("AwaitGenerator");
        if(generatorProp != getProperties().end() && Ichor::v1::any_cast<bool>(generatorProp->second)) {
            // Every iteration co_awaits a generator that has to wait for _evt before it can co_yield. That's where a coroutine
            // stack trace is recorded when DependencyManager::setCoroutineStackTracesEnabled(true) was called.
            _q->pushEvent<RunFunctionEventAsync>(getServiceId(), [this]() -> AsyncGenerator<IchorBehaviour> {
                for(uint32_t i = 0; i < EVENT_COUNT; i++) {
                    auto gen = waitForEvent(i);
                    GetThreadLocalEventQueue().pushEvent<RunFunctionEventAsync>(getServiceId(), [this]() -> AsyncGenerator<IchorBehaviour> {
                        _evt.set();
                        co_return {};
                    });
                    co_await gen.begin();
                }
                _q->pushEvent<QuitEvent>(getServiceId());
                co_return {};
            });
            co_return {};
        }

        _q->pushEvent<RunFunctionEventAsync>(getServiceId(), [this]() -> AsyncGenerator<IchorBehaviour> {
            for(uint32_t i = 0; i < EVENT_COUNT; i++) {
                co_await _evt;
                GetThreadLocalEventQueue().pushEvent<RunFunctionEventAsync>(getServiceId(), [this]() -> AsyncGenerator<IchorBehaviour> {
                    _evt.set();
                    co_return {};
                });
            }
            _q->pushEvent<QuitEvent>(getServiceId());
            co_return {};
        });
        _q->pushEvent<RunFunctionEventAsync>(getServiceId(), [this]() -> AsyncGenerator<IchorBehaviour> {
            _evt.set();
            co_return {};
        });
        co_return {};
    }

    Task<void> stop() final {
        co_return;
    }

    AsyncGenerator<uint32_t> waitForEvent(uint32_t i) {
        co_await _evt;
        co_yield i;
        co_return i;
    }

    void addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService &) {
        _logger = std::move(logger);
    }

    void removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*>, IService&) {
        _logger.reset();
    }

    void addDependencyInstance(Ichor::ScopedServiceProxy<IEventQueue*> q, IService&) {
        _q = std::move(q);
    }

    void removeDependencyInstance(Ichor::ScopedServiceProxy<IEventQueue*>, IService&) {
        _q.reset();
    }

    friend DependencyRegister;

    Ichor::ScopedServiceProxy<ILogger*> _logger {};
    Ichor::ScopedServiceProxy<IEventQueue*> _q {};
    AsyncAutoResetEvent _evt{};
};
