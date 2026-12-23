#include <ichor/DependencyManager.h>

void Ichor::DependencyManager::handleEvent(UpdateConfigEvent &evt, ProcessEventContext &) {
    auto const svcIt = _services.find(evt.serviceId);

    if(svcIt == _services.end()) {
        ICHOR_LOG_ERROR(_logger, "Couldn't update the config of service {}, missing from known services", evt.serviceId);
        return;
    }
    if(!svcIt->second->updateConfig(std::move(evt.config))) {
        ICHOR_LOG_ERROR(_logger, "Couldn't update the config of service {}:{}, it doesn't take this type at run time", evt.serviceId, svcIt->second->implementationName());
        return;
    }
    INTERNAL_DEBUG("UpdateConfigEvent {} {} {}:{}", evt.id, evt.deadline.relative.count(), evt.serviceId, svcIt->second->implementationName());
}
