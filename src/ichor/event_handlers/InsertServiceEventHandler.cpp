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

    // Inject the active services cmpMgr can be interested in. Those that aren't active yet get injected later on, when their own
    // DependencyOnlineEvent visits cmpMgr.
    [[maybe_unused]] uint64_t notActive{};
    for (auto *entry : possibleDependenciesOf(*cmpMgr)) {
        auto const key = entry->first;
        auto &mgr = entry->second;
        if (mgr->getServiceState() != ServiceState::ACTIVE) {
            notActive++;
            continue;
        }

        auto const filterProp = mgr->getProperties().find("Filter");
        const Filter *filter = nullptr;
        if (filterProp != cend(mgr->getProperties())) {
            filter = Ichor::v1::any_cast<Filter const *>(&filterProp->second);
        }

        if (filter != nullptr && !filter->compareTo(*cmpMgr.get())) {
            INTERNAL_DEBUG("InsertServiceEvent {} {}:{} can be interested in {}:{} but rejected by its filter '{}'", evt.id, cmpMgr->serviceId(), cmpMgr->implementationName(), key, mgr->implementationName(), filter->getDescription());
            continue;
        }

        auto startBehaviour = cmpMgr->dependencyOnline(mgr.get());

        INTERNAL_DEBUG("InsertServiceEvent {} {}:{} interested service is {}:{} startBehaviour {}", evt.id, cmpMgr->serviceId(), cmpMgr->implementationName(), key, mgr->implementationName(), startBehaviour);

        if(startBehaviour == StartBehaviour::DONE) {
            continue;
        }

        startAfterDependencyOnline(*cmpMgr, evt.priority);
    }

    INTERNAL_DEBUG("InsertServiceEvent {} {}:{} skipped {} services it can be interested in that are not active yet", evt.id, cmpMgr->serviceId(), cmpMgr->implementationName(), notActive);
}
