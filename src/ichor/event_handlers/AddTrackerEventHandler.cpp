#include <ichor/DependencyManager.h>

void Ichor::DependencyManager::handleEvent(AddTrackerEvent &evt, ProcessEventContext &) {
    INTERNAL_DEBUG("AddTrackerEvent {} {}", evt.id, evt.deadline.relative.count());

    auto const findTracker = [this, &evt]() -> DependencyTrackerInfo * {
        auto const trackers = _dependencyRequestTrackers.find(evt.interfaceNameHash);
        if(trackers == _dependencyRequestTrackers.end()) {
            return nullptr;
        }
        auto const tracker = std::ranges::find_if(trackers->second, [&evt](DependencyTrackerInfo const &info) {
            return info.svcId == evt.originatingService;
        });
        return tracker == trackers->second.end() ? nullptr : &*tracker;
    };

    auto *tracker = findTracker();
    if(tracker == nullptr) {
        return;
    }

    std::vector<v1::ReferenceCountedPointer<DependencyRequestEvent>> requests{};
    for(auto *entry : servicesRequesting(evt.interfaceNameHash)) {
        auto &mgr = entry->second;
        auto const *depRegistry = mgr->getDependencyRegistry();

        for (auto const &[interfaceHash, registration] : depRegistry->_registrations) {
            if(interfaceHash == evt.interfaceNameHash) {
                auto const &props = std::get<tl::optional<Properties>>(registration);
                requests.emplace_back(0u, mgr->serviceId(), Deadline::fromNow(std::min(mgr->getDeadline(), INTERNAL_DEPENDENCY_DEADLINE)), std::get<Dependency>(registration), props.has_value() ? &props.value() : tl::optional<Properties const *>{});
            }
        }
    }

    for(auto& request : requests) {
        // Looked up again for every request: a tracker or a service a factory starts can register trackers
        tracker = findTracker();
        if(tracker == nullptr) {
            return;
        }

        if(tracker->factory != nullptr) {
            handleFactoryRequest(*tracker, request->originatingService, request->deadline.relative, request->dependency, request->properties);
            continue;
        }

        auto gen = tracker->trackFunc(*request);
        gen.set_service_id(tracker->svcId);
        gen.set_deadline(evt.deadline);
        auto it = gen.begin();

        if(!it.get_finished()) {
            addScopedGenerator(it.get_promise_id(), ScopedGenerator{std::make_unique<AsyncGenerator<IchorBehaviour>>(std::move(gen)), std::move(request)});
        }
    }
}
