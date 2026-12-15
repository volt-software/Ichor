#pragma once

#include <utility>
#include <ichor/DependencyManager.h>
#include <ichor/PropertyAccess.h>
#include <ichor/services/logging/Logger.h>
#include "RuntimeCreatedService.h"

using namespace Ichor;
using namespace Ichor::v1;

// Creates a RuntimeCreatedService for every scope that services request an IRuntimeCreatedService for. Ichor offers it only to the services
// that requested it for that scope, and removes it once the last of them is removed or when this factory stops.
class FactoryService final {
public:
    FactoryService(DependencyManager *dm, IService *self, ScopedServiceProxy<ILogger> logger) : _logger(logger) {
        ICHOR_LOG_INFO(_logger, "FactoryService started");
        _factoryRegistration = dm->registerFactory<IRuntimeCreatedService>(this, self);
    }
    ~FactoryService() {
        ICHOR_LOG_INFO(_logger, "FactoryService stopped");
    }

private:
    // Requests with the same key share one service. Without a scope in the properties of the request, we decline: nothing gets created,
    // which probably prevents the requesting service from starting.
    tl::optional<std::string> factoryKey(v1::AlwaysNull<IRuntimeCreatedService*>, FactoryRequest const &req) {
        std::string const *scope = req.properties ? findProperty<std::string>(*req.properties.value(), "scope") : nullptr;

        if(scope == nullptr) {
            ICHOR_LOG_ERROR(_logger, "scope missing");
            return {};
        }

        ICHOR_LOG_INFO(_logger, "Tracked IRuntimeCreatedService request for scope {}", *scope);
        return *scope;
    }

    // The first request for a scope: create the service for it. Ichor binds it to the requesting service, and to the later ones with the same scope.
    tl::optional<ServiceIdType> createFor(v1::AlwaysNull<IRuntimeCreatedService*>, FactoryRequest const &req) {
        auto const &scope = getProperty<std::string>(*req.properties.value(), "scope");
        ICHOR_LOG_INFO(_logger, "Creating IRuntimeCreatedService for scope {}", scope);

        return GetThreadLocalManager().createServiceManager<RuntimeCreatedService, IRuntimeCreatedService>(Properties{{"scope", Ichor::v1::make_any<std::string>(scope)}})->getServiceId();
    }

    friend DependencyManager;

    ScopedServiceProxy<ILogger> _logger{};
    DependencyTrackerRegistration _factoryRegistration{};
};
