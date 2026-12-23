#include <ichor/DependencyManager.h>

void Ichor::DependencyManager::handleEvent(UpdatePropertiesEvent &evt, ProcessEventContext &) {
    auto const svcIt = _services.find(evt.serviceId);

    if(svcIt == _services.end() || !svcIt->second->updateProperties(std::move(evt.changes))) {
        ICHOR_LOG_ERROR(_logger, "Couldn't update the properties of service {}, {}", evt.serviceId, svcIt == _services.end() ? "missing from known services" : "it has none");
        return;
    }
    INTERNAL_DEBUG("UpdatePropertiesEvent {} {} {}:{}", evt.id, evt.deadline.relative.count(), evt.serviceId, svcIt->second->implementationName());
}
