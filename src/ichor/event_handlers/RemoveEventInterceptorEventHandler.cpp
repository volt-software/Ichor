#include <ichor/DependencyManager.h>

void Ichor::DependencyManager::handleEvent(RemoveEventInterceptorEvent &evt, ProcessEventContext &) {
    INTERNAL_DEBUG("RemoveEventInterceptorEvent {} {}", evt.id, evt.deadline.relative.count());

    // key.id = service id, key.type == event id
    auto const existingHandlers = _eventInterceptors.find(evt.eventType);
    if (existingHandlers != end(_eventInterceptors)) [[likely]] {
        std::erase_if(existingHandlers->second, [&evt](std::unique_ptr<EventInterceptInfo> const &info) noexcept {
            return info->interceptorId == evt.interceptorId;
        });
    }
}
