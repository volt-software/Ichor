#include <ichor/DependencyManager.h>

void Ichor::DependencyManager::handleEvent(StartServiceEvent &evt, ProcessEventContext &) {
    INTERNAL_DEBUG("StartServiceEvent {} {} {}", evt.id, evt.deadline.relative.count(), evt.serviceId);
    auto const svcIt = _services.find(evt.serviceId);

    if(svcIt == _services.end()) [[unlikely]] {
        INTERNAL_DEBUG("Couldn't start service {}, missing from known services", evt.serviceId);
        return;
    }

    auto &svc = *svcIt->second;
    // It can't be saved anymore
    if(svc._lifecycle.desired == v1::Detail::DesiredState::REMOVED) {
        return;
    }
    svc._lifecycle.desired = v1::Detail::DesiredState::RUNNING;
    svc._lifecycle.startFailed = false;
    reconcile(svc, evt.deadline.relative);
}
