#pragma once

#include <ichor/services/timer/TemplatedTimerFactory.h>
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
            return GetThreadLocalManager().createServiceManager<TimerFactory<TIMER, QUEUE>, ITimerFactory>(Properties{{"requestingSvcId", Ichor::v1::make_any<ServiceIdType>(req.requester)}}, req.deadline)->getServiceId();
        }

        /// From the stop() of self: Ichor then removes the created factories. Each stops its own timers, once the service it was created for
        /// doesn't use it anymore: the coroutines of that service can be waiting for them.
        void stop() {
            _registration.reset();
        }

    private:
        DependencyTrackerRegistration _registration{};
    };
}
