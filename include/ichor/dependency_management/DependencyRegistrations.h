#pragma once

#include <ichor/Deadline.h>
#include <ichor/Callbacks.h>
#include <ichor/Defines.h>

namespace Ichor {
    class [[nodiscard]] EventHandlerRegistration final {
    public:
        EventHandlerRegistration(CallbackKey key, RelativeDeadline deadline) noexcept : _key(key), _deadline(deadline) {}
        EventHandlerRegistration() noexcept = default;
        ~EventHandlerRegistration();

        EventHandlerRegistration(const EventHandlerRegistration&) = delete;
        EventHandlerRegistration(EventHandlerRegistration&& o) noexcept : _key(o._key), _deadline(o._deadline) {
            o._key.type = 0;
        }
        EventHandlerRegistration& operator=(const EventHandlerRegistration&) = delete;
        EventHandlerRegistration& operator=(EventHandlerRegistration&& o) noexcept {
            reset();
            _key = o._key;
            _deadline = o._deadline;
            o._key.type = 0;
            return *this;
        }

        void reset();
    private:
        CallbackKey _key{.id=ServiceIdType{0}, .type=0};
        RelativeDeadline _deadline{};
    };

    class [[nodiscard]] EventInterceptorRegistration final {
    public:
        EventInterceptorRegistration(ServiceIdType listeningServiceId, uint64_t interceptorId, uint64_t eventType, RelativeDeadline deadline) noexcept : _listeningServiceId(listeningServiceId), _interceptorId(interceptorId), _eventType(eventType), _deadline(deadline) {}
        EventInterceptorRegistration() noexcept = default;
        ~EventInterceptorRegistration();

        EventInterceptorRegistration(const EventInterceptorRegistration&) = delete;
        EventInterceptorRegistration(EventInterceptorRegistration&& o) noexcept : _listeningServiceId(o._listeningServiceId), _interceptorId(o._interceptorId), _eventType(o._eventType), _deadline(o._deadline) {
            o._interceptorId = 0;
        }
        EventInterceptorRegistration& operator=(const EventInterceptorRegistration&) = delete;
        EventInterceptorRegistration& operator=(EventInterceptorRegistration&& o) noexcept {
            reset();
            _interceptorId = o._interceptorId;
            _eventType = o._eventType;
            _deadline = o._deadline;
            o._interceptorId = 0;
            return *this;
        }

        void reset();
    private:
        ServiceIdType _listeningServiceId{0};
        uint64_t _interceptorId{0};
        uint64_t _eventType{0};
        RelativeDeadline _deadline{};
    };



    class [[nodiscard]] DependencyTrackerRegistration final {
    public:
        DependencyTrackerRegistration(ServiceIdType serviceId, uint64_t interfaceNameHash, RelativeDeadline deadline) noexcept : _serviceId(serviceId), _interfaceNameHash(interfaceNameHash), _deadline(deadline) {}
        DependencyTrackerRegistration() noexcept = default;
        ~DependencyTrackerRegistration();

        DependencyTrackerRegistration(const DependencyTrackerRegistration&) = delete;
        DependencyTrackerRegistration(DependencyTrackerRegistration&& o) noexcept : _serviceId(o._serviceId), _interfaceNameHash(o._interfaceNameHash), _deadline(o._deadline) {
            o._interfaceNameHash = 0;
        }
        DependencyTrackerRegistration& operator=(const DependencyTrackerRegistration&) = delete;
        DependencyTrackerRegistration& operator=(DependencyTrackerRegistration&& o) noexcept {
            reset();
            _serviceId = o._serviceId;
            _interfaceNameHash = o._interfaceNameHash;
            _deadline = o._deadline;
            o._interfaceNameHash = 0;
            return *this;
        }

        void reset();
    private:
        ServiceIdType _serviceId{0};
        uint64_t _interfaceNameHash{0};
        RelativeDeadline _deadline{};
    };
}
