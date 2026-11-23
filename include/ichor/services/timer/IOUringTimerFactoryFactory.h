#pragma once

#ifndef ICHOR_USE_LIBURING
#error "Ichor has not been compiled with io_uring support"
#endif

#include <ichor/services/timer/ITimerFactory.h>
#include <ichor/services/timer/ITimerTimerFactory.h>
#include <ichor/services/timer/TimerFactoryTracker.h>
#include <ichor/dependency_management/AdvancedService.h>
#include <ichor/event_queues/IIOUringQueue.h>
#include <ichor/DependencyManager.h>
#include <ichor/ScopedServiceProxy.h>

namespace Ichor::v1 {
    // NOLINTNEXTLINE(cppcoreguidelines-virtual-class-destructor): final, and ITimer's destructor is protected: nothing deletes it through another type. clang-tidy reports it on whichever declaration comes first.
    class IOUringTimer;

    /// This class creates timer factories for requesting services, providing the requesting services' serviceId to the factory/timers
    class IOUringTimerFactoryFactory final :  public ITimerTimerFactory, public AdvancedService<IOUringTimerFactoryFactory> {
    public:
        IOUringTimerFactoryFactory(DependencyRegister &reg, Properties props);
        ~IOUringTimerFactoryFactory() final = default;

        void addDependencyInstance(Ichor::ScopedServiceProxy<IIOUringQueue*>, IService&) noexcept;
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IIOUringQueue*>, IService&) noexcept;

        [[nodiscard]] std::vector<ServiceIdType> getCreatedTimerFactoryIds() const noexcept final;

    private:
        Task<tl::expected<void, Ichor::StartError>> start() final;
        Task<void> stop() final;

        AsyncGenerator<IchorBehaviour> handleDependencyRequest(v1::AlwaysNull<ITimerFactory*>, DependencyRequestEvent const &evt);
        AsyncGenerator<IchorBehaviour> handleDependencyUndoRequest(v1::AlwaysNull<ITimerFactory*>, DependencyUndoRequestEvent const &evt);

        friend DependencyManager;

        Ichor::ScopedServiceProxy<IIOUringQueue*> _q {};
        DependencyTrackerRegistration _trackerRegistration{};
        Detail::TimerFactoryTracker<IOUringTimer, IIOUringQueue> _tracker;
    };
}
