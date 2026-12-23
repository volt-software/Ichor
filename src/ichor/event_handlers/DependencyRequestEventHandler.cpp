#include <ichor/DependencyManager.h>

void Ichor::DependencyManager::handleEvent(DependencyRequestEvent &evt, ProcessEventContext &ctx) {
    INTERNAL_DEBUG("DependencyRequestEvent {} {} {} {}", evt.id, evt.deadline.relative.count(), evt.originatingService, evt.dependency.getInterfaceName());

    v1::ReferenceCountedPointer<Event> refEvt;
    // By index, looking the trackers up again after each one: a tracker or a service a factory starts can register trackers
    for(std::size_t i = 0; ; ++i) {
        auto const trackers = _dependencyRequestTrackers.find(evt.dependency.interfaceNameHash);
        if (trackers == end(_dependencyRequestTrackers) || i >= trackers->second.size()) {
            return;
        }
        DependencyTrackerInfo const &info = trackers->second[i];

        if(info.factory != nullptr) {
            handleFactoryRequest(info, evt.originatingService, evt.deadline.relative, evt.dependency, evt.properties);
            continue;
        }

        auto gen = info.trackFunc(evt);
        gen.set_service_id(info.svcId);
        gen.set_deadline(evt.deadline);
        auto it = gen.begin();

        if(!it.get_finished()) {
            if(!refEvt.has_value()) {
                refEvt = std::move(ctx.uniqueEvt);
                ctx.evt = refEvt.get();
            }
            addScopedGenerator(it.get_promise_id(), ScopedGenerator{std::make_unique<AsyncGenerator<IchorBehaviour>>(std::move(gen)), refEvt});
        }
    }
}
