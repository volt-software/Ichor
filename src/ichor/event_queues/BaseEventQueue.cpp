#include <ichor/event_queues/BaseEventQueue.h>
#include <ichor/ScopeGuard.h>
#include <ichor/stl/RealtimeMutex.h>
#include <atomic>
#include <csignal>
#include <mutex>

namespace Ichor::v1::Detail {
    extern std::atomic<bool> sigintQuit;
    void on_sigint(int sig);
}

namespace {
    struct SigIntCapture final {
        Ichor::v1::RealtimeMutex mutex{};
        uint64_t queues{}; // that capture it
        void (*previous)(int){SIG_DFL};
    };

    SigIntCapture &getSigIntCapture() {
        // Never destroyed, a queue can have static storage duration as well
        static auto &capture = *new SigIntCapture{};
        return capture;
    }
}

namespace Ichor {
    BaseEventQueue::BaseEventQueue() : _dm(*this) {
    }

    BaseEventQueue::~BaseEventQueue() {
        if(!_capturesSigInt) {
            return;
        }
        auto &capture = getSigIntCapture();
        std::scoped_lock const lock{capture.mutex};
        if(--capture.queues == 0 && ::signal(SIGINT, capture.previous) == SIG_ERR) {
            fmt::println("Couldn't unset signal handler");
        }
    }

    bool BaseEventQueue::startCapturingSigInt() {
        if(_capturesSigInt) {
            return true;
        }
        auto &capture = getSigIntCapture();
        std::scoped_lock const lock{capture.mutex};
        if(capture.queues == 0) {
            auto *const previous = ::signal(SIGINT, v1::Detail::on_sigint);
            if(previous == SIG_ERR) {
                fmt::println("Couldn't set signal");
                return false;
            }
            capture.previous = previous;
        }
        capture.queues++;
        _capturesSigInt = true;
        return true;
    }

    DependencyManager &BaseEventQueue::getManager() {
        return _dm;
    }

    void BaseEventQueue::reserveEvents(uint64_t amount) {
        _events.reserve(amount);
    }

    void BaseEventQueue::addEvent(std::unique_ptr<Event> &&event) {
        auto const at = event->deadline.at;
        auto const id = event->id;
        _events.push(at, id, std::move(event));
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
