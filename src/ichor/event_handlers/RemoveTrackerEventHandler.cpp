#include <ichor/DependencyManager.h>

void Ichor::DependencyManager::handleEvent(RemoveTrackerEvent &evt, ProcessEventContext &) {
    INTERNAL_DEBUG("RemoveTrackerEvent {} {}", evt.id, evt.priority);

    eraseDependencyTrackers(evt.originatingService, evt.interfaceNameHash);
}
