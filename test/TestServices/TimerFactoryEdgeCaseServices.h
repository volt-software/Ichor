#pragma once

#include <ichor/services/timer/ITimerFactory.h>
#include <ichor/coroutines/AsyncManualResetEvent.h>
#include <ichor/dependency_management/AdvancedService.h>
#include <ichor/events/RunFunctionEvent.h>

using namespace Ichor;
using namespace Ichor::v1;

extern std::atomic<uint64_t> evtGate;
inline std::atomic<uint64_t> countingTimerCallbacks{};

class ITimerEdgeCaseService {
public:
    [[nodiscard]] virtual uint64_t getRestarts() const noexcept = 0;
    virtual void stopTimerAndDestroyItWhenStopped() = 0;
protected:
    ~ITimerEdgeCaseService() = default;
};

/// Has a repeating timer that only counts its callbacks, without touching the service, so that it is safe even if callbacks wrongly
/// keep running after the service stopped. The timer is detached, so that only its factory stops it.
class CountingTimerService final {
public:
    explicit CountingTimerService(ScopedServiceProxy<ITimerFactory> factory) {
        auto timer = factory->createTimer();
        timer.setChronoInterval(std::chrono::milliseconds(1));
        timer.setCallback([]() {
            countingTimerCallbacks++;
        });
        timer.startTimer();
        timer.detach();
    }
};

/// A fire-once timer restarting itself from its callback, and a timer whose stop callback destroys it.
class TimerEdgeCaseService final : public ITimerEdgeCaseService {
public:
    explicit TimerEdgeCaseService(ScopedServiceProxy<ITimerFactory> factory) : _factory(factory), _restarting(factory->createTimer()), _destroyedOnStop(factory->createTimer()) {
        _restarting.setChronoInterval(std::chrono::milliseconds(1));
        _restarting.setFireOnce(true);
        _restarting.setCallback([this]() {
            if(++_restarts < 3) {
                if(!_restarting.startTimer()) {
                    std::terminate();
                }
            } else {
                evtGate++;
            }
        });
        _restarting.startTimer();

        // The thread based Timer is STOPPING until its thread wakes up, which may be long enough for the factory to start stopping in between.
        _destroyedOnStop.setChronoInterval(std::chrono::milliseconds(200));
        _destroyedOnStop.setCallback([]() {});
        _destroyedOnStop.startTimer();
    }

    [[nodiscard]] uint64_t getRestarts() const noexcept final {
        return _restarts;
    }

    void stopTimerAndDestroyItWhenStopped() final {
        _destroyedOnStop.stopTimer([factory = _factory, id = _destroyedOnStop.getTimerId()]() mutable {
            factory->destroyTimerIfStopped(id);
        });
    }

private:
    ScopedServiceProxy<ITimerFactory> _factory;
    TimerRef _restarting;
    TimerRef _destroyedOnStop;
    uint64_t _restarts{};
};

/// Waits for its own timers in all the places where that can be while it has to stop
class TimerWaitingService final : public AdvancedService<TimerWaitingService> {
public:
    enum class Waits : uint8_t {
        IN_COROUTINE, // for several timers, the later ones are created while it has to stop
        IN_START,
        IN_STOP,
        IN_OVERLAPPING_CALLBACKS // of a timer with a shorter interval than they take
    };
    struct Config {
        Waits waits{};
        std::atomic<bool> *waiting{}; // except for IN_STOP, which is set once started
        std::atomic<uint64_t> *finished{};
        std::atomic<bool> *stopped{};
    };

    TimerWaitingService(DependencyRegister &reg, Properties props, Config config) : AdvancedService(std::move(props)), _config(config) {
        reg.registerDependency<ITimerFactory>(this, DependencyFlags::REQUIRED);
    }
    ~TimerWaitingService() final = default;

    void addDependencyInstance(Ichor::ScopedServiceProxy<ITimerFactory*> factory, IService &) {
        _factory = std::move(factory);
    }
    void removeDependencyInstance(Ichor::ScopedServiceProxy<ITimerFactory*>, IService &) {
        _factory.reset();
    }

private:
    Task<tl::expected<void, Ichor::StartError>> start() final {
        switch(_config.waits) {
            case Waits::IN_COROUTINE:
                GetThreadLocalEventQueue().pushEvent<RunFunctionEventAsync>(getServiceId(), [this]() -> AsyncGenerator<IchorBehaviour> {
                    co_await waitForTimers();
                    co_return {};
                });
                break;
            case Waits::IN_START:
                co_await waitForTimers();
                break;
            case Waits::IN_STOP:
                *_config.waiting = true;
                break;
            case Waits::IN_OVERLAPPING_CALLBACKS:
                _repeating = _factory->createTimer();
                _repeating->setChronoInterval(std::chrono::milliseconds(5));
                _repeating->setCallbackAsync([this]() -> AsyncGenerator<IchorBehaviour> {
                    co_await waitForTimers();
                    co_return {};
                });
                _repeating->startTimer();
                break;
        }
        co_return {};
    }

    Task<void> stop() final {
        if(_config.waits == Waits::IN_STOP) {
            co_await waitForTimers();
        }
        _repeating.reset();
        *_config.stopped = true;
        co_return;
    }

    Task<void> waitForTimers() {
        for(uint32_t i = 0; i < 3; i++) {
            AsyncManualResetEvent expired;
            auto timer = _factory->createTimer();
            timer.setFireOnce(true);
            timer.setChronoInterval(std::chrono::milliseconds(30));
            timer.setCallback([&expired]() {
                expired.set();
            });
            timer.startTimer();
            *_config.waiting = true;
            co_await expired;
        }
        (*_config.finished)++;
    }

    Config _config;
    Ichor::ScopedServiceProxy<ITimerFactory*> _factory{};
    tl::optional<TimerRef> _repeating{};

    friend DependencyRegister;
};
