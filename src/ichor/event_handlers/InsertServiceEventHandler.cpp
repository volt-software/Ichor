#include <ichor/DependencyManager.h>
#include <ichor/dependency_management/IServiceInterestedLifecycleManager.h>

void Ichor::DependencyManager::handleEvent(InsertServiceEvent &evt, ProcessEventContext &) {
    INTERNAL_DEBUG("InsertServiceEvent {} {} {}:{}", evt.id, evt.deadline.relative.count(), evt.originatingService, evt.mgr->implementationName());
    auto svcIt = _services.emplace(evt.originatingService, std::move(evt.mgr));
    auto &svc = *svcIt.first->second;
    indexService(svc);

    // If a service requests IService, we interpret it to mean a reference to itself, not just all services in existence.
    Ichor::v1::Detail::IServiceInterestedLifecycleManager selfMgr{svc.getIService()};
    svc.takeProvider(&selfMgr);

    if(auto const *registry = svc.getDependencyRegistry(); registry != nullptr && !registry->empty()) {
        svc._lifecycle.search = v1::Detail::ProviderSearch::ALL;
    }
    markDirty(svc);
}
