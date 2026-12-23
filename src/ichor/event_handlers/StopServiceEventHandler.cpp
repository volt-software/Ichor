#include <ichor/DependencyManager.h>

void Ichor::DependencyManager::handleEvent(StopServiceEvent &evt, ProcessEventContext &) {
    INTERNAL_DEBUG("StopServiceEvent {} {} {} removeAfter {}", evt.id, evt.priority, evt.serviceId, evt.removeAfter);
    auto const svcIt = _services.find(evt.serviceId);

    if(svcIt == _services.end()) [[unlikely]] {
        return;
    }

    auto &svc = *svcIt->second;
    if(svc.isInternalManager()) {
        return;
    }
    if(evt.removeAfter) {
        if(evt.originatingService == evt.serviceId && svc._lifecycle.desired != v1::Detail::DesiredState::REMOVED) {
            if(auto const binding = _bindings.find(evt.serviceId); binding != _bindings.end()) {
                binding->second.lost = true;
            }
        }
        svc._lifecycle.desired = v1::Detail::DesiredState::REMOVED;
    } else if(svc._lifecycle.desired == v1::Detail::DesiredState::RUNNING) {
        svc._lifecycle.desired = v1::Detail::DesiredState::STOPPED;
    }
    reconcile(svc, evt.priority);
    checkIfCanQuit();
}
