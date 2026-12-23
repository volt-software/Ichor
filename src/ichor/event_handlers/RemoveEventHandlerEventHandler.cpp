#include <ichor/DependencyManager.h>

void Ichor::DependencyManager::handleEvent(RemoveEventHandlerEvent &evt, ProcessEventContext &) {
    INTERNAL_DEBUG("RemoveEventHandlerEvent {} {}", evt.id, evt.deadline.relative.count());

    // key.id = service id, key.type == event id
    auto const existingHandlers = _eventCallbacks.find(evt.key.type);
    if (existingHandlers != end(_eventCallbacks)) [[likely]] {
        std::erase_if(existingHandlers->second, [&evt](std::unique_ptr<EventCallbackInfo> const &info) noexcept {
            return info->listeningServiceId == ServiceIdType{evt.key.id};
        });
    }
}
