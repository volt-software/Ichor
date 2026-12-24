#include <ichor/event_queues/BaseEventQueue.h>
#include <ichor/ScopeGuard.h>
#include <atomic>

namespace Ichor::v1::Detail {
    extern std::atomic<bool> sigintQuit;
}

namespace Ichor {
    BaseEventQueue::BaseEventQueue() : _dm(*this) {
    }

    DependencyManager &BaseEventQueue::getManager() {
        return _dm;
    }

    void BaseEventQueue::reserveEvents(uint64_t amount) {
        _events.reserve(amount);
    }

    void BaseEventQueue::startDm() {
        _dm.start();
    }

    void BaseEventQueue::processEvent(std::unique_ptr<Event> &evt) {
        _currentDeadline = evt->deadline;
        ScopeGuard const done{[this]() noexcept { _currentDeadline.reset(); }};
        _dm.processEvent(evt);
    }

    Deadline BaseEventQueue::getCurrentDeadline() const noexcept {
        return _currentDeadline ? *_currentDeadline : Deadline::fromNow(DEFAULT_DEADLINE);
    }

    bool BaseEventQueue::shouldYield() const noexcept {
        // Quitting because of a signal starts in the event loop
        return v1::Detail::sigintQuit.load(std::memory_order_acquire) || hasBefore(getCurrentDeadline().at);
    }

    bool BaseEventQueue::hasBefore(std::chrono::steady_clock::time_point at) const noexcept {
        return _events.hasBefore(at);
    }

    void BaseEventQueue::stopDm() {
        _dm.stop();
    }

    void BaseEventQueue::continueQuit() {
        _dm.continueQuit();
    }

    void BaseEventQueue::addInternalServiceManager(std::unique_ptr<ILifecycleManager> svc) {
        _dm.addInternalServiceManager(std::move(svc));
    }
}
