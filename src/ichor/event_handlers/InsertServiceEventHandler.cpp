#include <ichor/DependencyManager.h>
#include <ichor/Filter.h>
#include <ichor/stl/Any.h>
#include <ichor/dependency_management/IServiceInterestedLifecycleManager.h>

void Ichor::DependencyManager::handleEvent(InsertServiceEvent &evt, ProcessEventContext &) {
    INTERNAL_DEBUG("InsertServiceEvent {} {} {}:{}", evt.id, evt.priority, evt.originatingService, evt.mgr->implementationName());
    auto svcIt = _services.emplace(evt.originatingService, std::move(evt.mgr));
    auto &cmpMgr = svcIt.first->second;
    indexService(*cmpMgr);

    // If a service requests IService, we interpret it to mean a reference to itself, not just all services in existence.
    Ichor::v1::Detail::IServiceInterestedLifecycleManager selfMgr{cmpMgr->getIService()};
    if(cmpMgr->dependencyOnline(&selfMgr) == StartBehaviour::STARTED) {
        startAfterDependencyOnline(*cmpMgr, evt.priority);
    }

    if(cmpMgr->getDependencyRegistry() == nullptr || cmpMgr->getDependencyRegistry()->empty()) {
        return;
    }

    injectActiveProviders(*cmpMgr, evt.priority, false);
}

// Those that aren't active yet get injected later on, when their own DependencyOnlineEvent visits svc.
void Ichor::DependencyManager::injectActiveProviders(ILifecycleManager &svc, uint64_t priority, bool onlyMissing) {
    for (auto *entry : activeProvidersFor(svc, onlyMissing)) {
        auto const key = entry->first;
        auto &mgr = entry->second;
        auto const filterProp = mgr->getProperties().find("Filter");
        const Filter *filter = nullptr;
        if (filterProp != cend(mgr->getProperties())) {
            filter = Ichor::v1::any_cast<Filter const *>(&filterProp->second);
        }

        if (filter != nullptr && !filter->compareTo(svc)) {
            INTERNAL_DEBUG("injectActiveProviders {}:{} can be interested in {}:{} but rejected by its filter '{}'", svc.serviceId(), svc.implementationName(), key, mgr->implementationName(), filter->getDescription());
            continue;
        }

        auto startBehaviour = svc.dependencyOnline(mgr.get());

        INTERNAL_DEBUG("injectActiveProviders {}:{} interested service is {}:{} startBehaviour {}", svc.serviceId(), svc.implementationName(), key, mgr->implementationName(), startBehaviour);

        if(startBehaviour == StartBehaviour::DONE) {
            continue;
        }

        startAfterDependencyOnline(svc, priority);
    }
}

void Ichor::DependencyManager::replaceLostProviders(ILifecycleManager &svc, uint64_t priority) {
    auto const *registry = svc.getDependencyRegistry();
    if(_quitEventReceived || registry == nullptr) {
        return;
    }

    if(svc.getServiceState() > ServiceState::ACTIVE) {
        if(std::ranges::any_of(registry->_registrations, [](auto const &registration) noexcept { return missesItsProvider(std::get<Dependency>(registration.second)); })) {
            _lostProvidersWhileStopping.emplace(svc.serviceId());
        }
        return;
    }
    injectActiveProviders(svc, priority, true);
}
