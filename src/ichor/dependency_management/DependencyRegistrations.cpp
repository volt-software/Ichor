#include <ichor/dependency_management/DependencyRegistrations.h>
#include <ichor/event_queues/IEventQueue.h>

namespace Ichor::v1::Detail {
    constinit thread_local extern DependencyManager *_local_dm;
}

Ichor::EventHandlerRegistration::~EventHandlerRegistration() {
    reset();
}

void Ichor::EventHandlerRegistration::reset() {
    if(_key.type != 0) {
        Ichor::GetThreadLocalEventQueue().pushEventWithDeadline<RemoveEventHandlerEvent>(_key.id, _deadline, _key);
        _key.type = 0;
    }
}

Ichor::EventInterceptorRegistration::~EventInterceptorRegistration() {
    reset();
}

void Ichor::EventInterceptorRegistration::reset() {
    if(Ichor::v1::Detail::_local_dm != nullptr && _interceptorId != 0) {
        Ichor::GetThreadLocalEventQueue().pushEventWithDeadline<RemoveEventInterceptorEvent>(_listeningServiceId, _deadline, _interceptorId, _eventType);
        _interceptorId = 0;
    }
}

Ichor::DependencyTrackerRegistration::~DependencyTrackerRegistration() {
    reset();
}

void Ichor::DependencyTrackerRegistration::reset() {
    if(_interfaceNameHash != 0) {
        Ichor::GetThreadLocalEventQueue().pushEventWithDeadline<RemoveTrackerEvent>(_serviceId, _deadline, _interfaceNameHash);
        _interfaceNameHash = 0;
    }
}
