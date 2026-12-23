#pragma once

#include <ichor/dependency_management/AdvancedService.h>

namespace Ichor {
    struct IStopsInAsyncStartService {
    };

    struct StopsInAsyncStartService final : public IStopsInAsyncStartService, public AdvancedService<StopsInAsyncStartService> {
        StopsInAsyncStartService() = default;
        ~StopsInAsyncStartService() final = default;

        Task<tl::expected<void, Ichor::StartError>> start() final {
            co_await GetThreadLocalManager().pushEventWithDeadlineAsync<StopServiceEvent>(getServiceId(), std::chrono::milliseconds(5), false, getServiceId());
            GetThreadLocalEventQueue().pushEvent<QuitEvent>(getServiceId());

            co_return {};
        }

        Task<void> stop() final {
            co_return;
        }
    };
}
