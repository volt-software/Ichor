#pragma once

#include <ichor/DependencyManager.h>
#include <ichor/dependency_management/AdvancedService.h>
#include <ichor/services/logging/Logger.h>
#include <ichor/PropertyAccess.h>
#include <ichor/ScopedServiceProxy.h>
#include <ichor/dependency_management/Dependencies.h>

namespace Ichor::v1 {
    struct ILoggerFactory {
        virtual void setDefaultLogLevel(LogLevel level) = 0;
        [[nodiscard]] virtual LogLevel getDefaultLogLevel() const = 0;

        protected:
            ~ILoggerFactory() = default;
    };

    template<typename LogT>
    class LoggerFactory final : public ILoggerFactory, public AdvancedService<LoggerFactory<LogT>> {
    public:
        using Dependencies = Ichor::Dependencies<Required<IFrameworkLogger>>;
        using Creates = Ichor::Creates<ILogger>;

        explicit LoggerFactory(Properties props) : AdvancedService<LoggerFactory<LogT>>(std::move(props)) {
            auto logLevelProp = AdvancedService<LoggerFactory<LogT>>::getProperties().find("DefaultLogLevel");
            if(logLevelProp != end(AdvancedService<LoggerFactory<LogT>>::getProperties())) {
                setDefaultLogLevel(Ichor::v1::any_cast<LogLevel>(logLevelProp->second));
            }
        }
        ~LoggerFactory() final = default;

        void setDefaultLogLevel(LogLevel level) final {
            _defaultLevel = level;
        }

        [[nodiscard]] LogLevel getDefaultLogLevel() const final {
            return _defaultLevel;
        }

    private:
        Task<tl::expected<void, Ichor::StartError>> start() final {
            _loggerFactoryRegistration = GetThreadLocalManager().template registerFactory<ILogger>(this, this);
            co_return {};
        }

        Task<void> stop() final {
            _loggerFactoryRegistration.reset();
            co_return;
        }

        /// The level of loggers it creates from now on
        void onPropertiesChanged(Properties const &changed) final {
            setDefaultLogLevel(Ichor::v1::getPropertyOr<LogLevel>(changed, "DefaultLogLevel", getDefaultLogLevel()));
        }

        void addDependencyInstance(Ichor::ScopedServiceProxy<IFrameworkLogger*> logger, IService&) noexcept {
            _logger = std::move(logger);
        }

        void removeDependencyInstance(Ichor::ScopedServiceProxy<IFrameworkLogger*>, IService&) noexcept {
            _logger.reset();
        }

        /// A logger for every service requesting one, with the LogLevel it requested or the default level
        tl::optional<ServiceIdType> createFor(v1::AlwaysNull<ILogger*>, FactoryRequest const &req) {
            auto requestedLevel = _defaultLevel;
            if(req.properties) {
                requestedLevel = Ichor::v1::getPropertyOr<LogLevel>(*req.properties.value(), "LogLevel", requestedLevel);
            }

            auto newLogger = GetThreadLocalManager().template createServiceManager<LogT, ILogger>(Properties{{"LogLevel", Ichor::v1::make_any<LogLevel>(requestedLevel)}}, req.deadline);
            ICHOR_LOG_TRACE(_logger, "created logger {} for svcid {}", newLogger->getServiceId(), req.requester);
            return newLogger->getServiceId();
        }

        friend DependencyRegister;
        friend DependencyManager;

        Ichor::ScopedServiceProxy<IFrameworkLogger*> _logger {};
        DependencyTrackerRegistration _loggerFactoryRegistration{};
        LogLevel _defaultLevel{LogLevel::LOG_ERROR};
    };
}
