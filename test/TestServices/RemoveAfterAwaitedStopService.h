#pragma once

#include <ichor/dependency_management/AdvancedService.h>
#include <ichor/events/RunFunctionEvent.h>
#include "UselessService.h"
#include <ichor/ScopedServiceProxy.h>

using namespace Ichor::v1;

namespace Ichor {
	struct IRemoveAfterAwaitedStopService {
	};

	template <bool PUSH_STOP>
	struct RemoveAfterAwaitedStopService final : public IRemoveAfterAwaitedStopService, public AdvancedService<RemoveAfterAwaitedStopService<PUSH_STOP>> {
		RemoveAfterAwaitedStopService(DependencyRegister &reg, Properties props) : AdvancedService<RemoveAfterAwaitedStopService<PUSH_STOP>>(std::move(props)) {
			reg.registerDependency<IUselessService>(this, DependencyFlags::REQUIRED);
		}
		~RemoveAfterAwaitedStopService() final = default;

		Task<tl::expected<void, Ichor::StartError>> start() final {
			if constexpr (PUSH_STOP) {
				GetThreadLocalEventQueue().pushEventWithDeadline<StopServiceEvent>(AdvancedService<RemoveAfterAwaitedStopService<PUSH_STOP>>::getServiceId(), INTERNAL_DEPENDENCY_DEADLINE, AdvancedService<RemoveAfterAwaitedStopService<PUSH_STOP>>::getServiceId(), true);
			}
			co_return {};
		}

		Task<void> stop() final {
			GetThreadLocalEventQueue().pushEventWithDeadline<RunFunctionEvent>(AdvancedService<RemoveAfterAwaitedStopService<PUSH_STOP>>::getServiceId(), std::chrono::microseconds(100), [this]() {
				_evt.set();
			});
			co_await _evt;
			GetThreadLocalEventQueue().pushEventWithDeadline<QuitEvent>(AdvancedService<RemoveAfterAwaitedStopService<PUSH_STOP>>::getServiceId(), std::chrono::milliseconds(2000));

			co_return;
		}

		void addDependencyInstance(Ichor::ScopedServiceProxy<IUselessService*>, IService &) {
		}

		void removeDependencyInstance(Ichor::ScopedServiceProxy<IUselessService*>, IService&) {
		}

		Ichor::AsyncManualResetEvent _evt;
	};

	struct DependingOnRemoveAfterAwaitedStopService final : public AdvancedService<DependingOnRemoveAfterAwaitedStopService> {
		DependingOnRemoveAfterAwaitedStopService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
			reg.registerDependency<IRemoveAfterAwaitedStopService>(this, DependencyFlags::REQUIRED);
		}
		~DependingOnRemoveAfterAwaitedStopService() final = default;

		Task<tl::expected<void, Ichor::StartError>> start() final {
			GetThreadLocalEventQueue().pushEventWithDeadline<StopServiceEvent>(getServiceId(), INTERNAL_DEPENDENCY_DEADLINE, _svcId, true);
			co_return {};
		}

		Task<void> stop() final {
			GetThreadLocalEventQueue().pushEventWithDeadline<RunFunctionEvent>(getServiceId(), std::chrono::milliseconds(2000), [this]() {
				_evt.set();
			});
			co_await _evt;
			co_return;
		}

		void addDependencyInstance(Ichor::ScopedServiceProxy<IRemoveAfterAwaitedStopService*>, IService &svc) {
			_svcId = svc.getServiceId();
		}

		void removeDependencyInstance(Ichor::ScopedServiceProxy<IRemoveAfterAwaitedStopService*>, IService&) {
		}

		ServiceIdType _svcId{};
		Ichor::AsyncManualResetEvent _evt;
	};
}
