#pragma once

#ifdef ICHOR_USE_SPDLOG

#include <vector>
#include <memory>
#include <ichor/dependency_management/AdvancedService.h>
#include <ichor/services/clock/IClock.h>
#include <ichor/ScopedServiceProxy.h>

namespace spdlog::sinks {
    class sink;
}

namespace Ichor::v1 {
    class ISpdlogSharedService {
    public:
        [[nodiscard]] virtual std::vector<std::shared_ptr<spdlog::sinks::sink>> const& getSinks() const noexcept = 0;
    protected:
        ~ISpdlogSharedService() = default;
    };

    class SpdlogSharedService final : public ISpdlogSharedService, public AdvancedService<SpdlogSharedService> {
    public:
        /// The IClock names the log file
        SpdlogSharedService(DependencyRegister &reg, Properties props);
        ~SpdlogSharedService() final = default;

        [[nodiscard]] std::vector<std::shared_ptr<spdlog::sinks::sink>> const& getSinks() const noexcept final;
    private:
        Task<tl::expected<void, Ichor::StartError>> start() final;
        Task<void> stop() final;

        void addDependencyInstance(Ichor::ScopedServiceProxy<IClock*> clock, IService&);
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IClock*> clock, IService&);

        friend DependencyRegister;

        std::vector<std::shared_ptr<spdlog::sinks::sink>> _sinks;
        Ichor::ScopedServiceProxy<IClock*> _clock {};
    };
}

#endif
