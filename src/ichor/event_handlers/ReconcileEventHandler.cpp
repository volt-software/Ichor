#include <ichor/DependencyManager.h>

void Ichor::DependencyManager::handleEvent(ReconcileEvent &evt, ProcessEventContext &) {
    INTERNAL_DEBUG("ReconcileEvent {} {}", evt.id, evt.priority);

    reconcileDirtyServices(evt.priority);
    checkIfCanQuit();
}
