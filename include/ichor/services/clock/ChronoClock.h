#pragma once

#include <ichor/services/clock/IClock.h>
#include <ichor/dependency_management/AdvancedService.h>

namespace Ichor::v1 {
    /// The IClock for normal programs: std::chrono::steady_clock and std::chrono::system_clock.
    /// dm.createServiceManager<ChronoClock, IClock>();
    class ChronoClock final : public IClock, public AdvancedService<ChronoClock> {
    public:
        ChronoClock() = default;

        [[nodiscard]] std::chrono::steady_clock::time_point steadyNow() const noexcept final {
            return std::chrono::steady_clock::now();
        }

        [[nodiscard]] std::chrono::system_clock::time_point systemNow() const noexcept final {
            return std::chrono::system_clock::now();
        }
    };
}
