#include <ichor/DependencyManager.h>

void Ichor::DependencyManager::handleEvent(StopServiceEvent &evt, ProcessEventContext &) {
    INTERNAL_DEBUG("StopServiceEvent {} {} {} removeAfter {}", evt.id, evt.deadline.relative.count(), evt.serviceId, evt.removeAfter);
    auto const svcIt = _services.find(evt.serviceId);

    if(svcIt == _services.end()) [[unlikely]] {
        return;
    }

    auto &svc = *svcIt->second;
    if(svc.isInternalManager()) {
        return;
    }
    if(evt.removeAfter) {
        svc._lifecycle.desired = v1::Detail::DesiredState::REMOVED;
    } else if(svc._lifecycle.desired == v1::Detail::DesiredState::RUNNING) {
        svc._lifecycle.desired = v1::Detail::DesiredState::STOPPED;
    }
    reconcile(svc, evt.deadline.relative);
    checkIfCanQuit();
}
