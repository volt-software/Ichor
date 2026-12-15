#pragma once

#include <ichor/services/timer/TemplatedTimerFactory.h>
#include <ichor/services/timer/IInternalTimerFactory.h>
#include <ichor/DependencyManager.h>
#include <vector>

namespace Ichor::v1::Detail {
    /// The shared part of TimerFactoryFactory and IOUringTimerFactoryFactory: a factory (see DependencyManager::registerFactory()) of a
    /// TimerFactory<TIMER, QUEUE> for every service requesting an ITimerFactory, which Ichor removes when that service doesn't need it anymore.
    template <typename TIMER, typename QUEUE>
    class TimerFactoryTracker final {
    public:
        [[nodiscard]] static std::vector<ServiceIdType> getCreatedTimerFactoryIds(ServiceIdType selfId) noexcept {
            return GetThreadLocalManager().getServicesCreatedBy(selfId);
        }

        /// From the start() of self
        void start(IService *self) {
            _registration = GetThreadLocalManager().registerFactory<ITimerFactory>(this, self);
        }

        tl::optional<ServiceIdType> createFor(v1::AlwaysNull<ITimerFactory*>, FactoryRequest const &req) {
            INTERNAL_IO_DEBUG("TimerFactoryTracker createFor {}", req.requester);
            return GetThreadLocalManager().createServiceManager<TimerFactory<TIMER, QUEUE>, InternalTimerFactory, ITimerFactory>(Properties{{"requestingSvcId", Ichor::v1::make_any<ServiceIdType>(req.requester)}}, req.priority)->getServiceId();
        }

        /// From the stop() of self: stops the timers of all created factories, after which Ichor stops and removes them. No new ones get
        /// created while stopping.
        Task<void> stop(ServiceIdType selfId) {
            INTERNAL_IO_DEBUG("TimerFactoryTracker {} stop", selfId);

            for(auto const factoryId : GetThreadLocalManager().getServicesCreatedBy(selfId)) {
                auto svc = GetThreadLocalManager().getService<InternalTimerFactory>(factoryId);

                if(svc) {
                    co_await (*svc).first->stopAllTimers();
                }
            }
            _registration.reset();

            INTERNAL_IO_DEBUG("TimerFactoryTracker {} stop done", selfId);
            co_return;
        }

    private:
        DependencyTrackerRegistration _registration{};
    };
}
