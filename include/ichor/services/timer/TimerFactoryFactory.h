#pragma once

#include <ichor/services/timer/ITimerFactory.h>
#include <ichor/services/timer/ITimerTimerFactory.h>
#include <ichor/services/timer/TimerFactoryTracker.h>
#include <ichor/dependency_management/AdvancedService.h>
#include <ichor/event_queues/IEventQueue.h>
#include <ichor/DependencyManager.h>

namespace Ichor::v1 {
    // NOLINTNEXTLINE(cppcoreguidelines-virtual-class-destructor): final, and ITimer's destructor is protected: nothing deletes it through another type. clang-tidy reports it on whichever declaration comes first.
    class Timer;

    // Oh god, we're turning into java
    /// This class creates timer factories for requesting services, providing the requesting services' serviceId to the factory/timers
    class TimerFactoryFactory final : public ITimerTimerFactory, public AdvancedService<TimerFactoryFactory> {
    public:
        using Creates = Ichor::Creates<ITimerFactory>;

        TimerFactoryFactory() = default;
        ~TimerFactoryFactory() final = default;

        [[nodiscard]] std::vector<ServiceIdType> getCreatedTimerFactoryIds() const noexcept final;

    private:
        Task<tl::expected<void, Ichor::StartError>> start() final;
        Task<void> stop() final;

        friend DependencyManager;

        Detail::TimerFactoryTracker<Timer, IEventQueue> _tracker;
    };
}
