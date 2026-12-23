#include <ichor/DependencyManager.h>

void Ichor::DependencyManager::handleEvent(RemoveTrackerEvent &evt, ProcessEventContext &) {
    INTERNAL_DEBUG("RemoveTrackerEvent {} {}", evt.id, evt.deadline.relative.count());

    eraseDependencyTrackers(evt.originatingService, evt.interfaceNameHash);
}
