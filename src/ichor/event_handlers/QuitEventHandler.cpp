#include <ichor/DependencyManager.h>

void Ichor::DependencyManager::handleEvent(QuitEvent &evt, ProcessEventContext &) {
    INTERNAL_DEBUG("QuitEvent {} {} {}", evt.id, evt.deadline.relative.count(), evt.originatingService);

    quitServices();
    checkIfCanQuit();
}
