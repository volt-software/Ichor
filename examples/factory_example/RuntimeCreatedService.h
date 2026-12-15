#pragma once

#include <ichor/ScopedServiceProxy.h>
#include <ichor/services/logging/Logger.h>

using namespace Ichor;
using namespace Ichor::v1;

struct IRuntimeCreatedService {
};

class RuntimeCreatedService final : public IRuntimeCreatedService {
public:
    RuntimeCreatedService(IService *self, ScopedServiceProxy<ILogger> logger) : _logger(logger) {
        auto const& scope = Ichor::v1::getProperty<std::string>(self->getProperties(), "scope");
        ICHOR_LOG_INFO(_logger, "RuntimeCreatedService started with scope {}", scope);
    }

    RuntimeCreatedService(const RuntimeCreatedService&) = delete;
    RuntimeCreatedService(RuntimeCreatedService&&) = delete;
    RuntimeCreatedService& operator=(const RuntimeCreatedService&) = delete;
    RuntimeCreatedService& operator=(RuntimeCreatedService&&) = delete;
    ~RuntimeCreatedService() {
        ICHOR_LOG_INFO(_logger, "RuntimeCreatedService stopped");
    }

private:
    ScopedServiceProxy<ILogger> _logger{};
};
