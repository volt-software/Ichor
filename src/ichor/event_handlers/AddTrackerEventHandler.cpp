#include <ichor/DependencyManager.h>

void Ichor::DependencyManager::handleEvent(AddTrackerEvent &evt, ProcessEventContext &) {
    INTERNAL_DEBUG("AddTrackerEvent {} {}", evt.id, evt.priority);

    if(auto const trackers = _dependencyRequestTrackers.find(evt.interfaceNameHash); trackers != _dependencyRequestTrackers.end()) {
        for(auto &tracker : trackers->second) {
            if(tracker.svcId != evt.originatingService) {
                continue;
            }

            std::vector<v1::ReferenceCountedPointer<DependencyRequestEvent>> requests{};
            for(auto *entry : servicesRequesting(evt.interfaceNameHash)) {
                auto &mgr = entry->second;
                auto const *depRegistry = mgr->getDependencyRegistry();

                for (auto const &[interfaceHash, registration] : depRegistry->_registrations) {
                    if(interfaceHash == evt.interfaceNameHash) {
                        auto const &props = std::get<tl::optional<Properties>>(registration);
                        requests.emplace_back(0u, mgr->serviceId(), std::min(mgr->getPriority(), INTERNAL_DEPENDENCY_EVENT_PRIORITY), std::get<Dependency>(registration), props.has_value() ? &props.value() : tl::optional<Properties const *>{});
                    }
                }
            }

            for(auto& request : requests) {
                auto gen = tracker.trackFunc(*request);
                gen.set_service_id(tracker.svcId);
                gen.set_priority(evt.priority);
                auto it = gen.begin();

                if(!it.get_finished()) {
                    addScopedGenerator(it.get_promise_id(), ScopedGenerator{std::make_unique<AsyncGenerator<IchorBehaviour>>(std::move(gen)), std::move(request)});
                    // _scopedEvents.emplace(it.get_promise_id(), std::move(request));
                }
            }

            break;
        }
    }
}
