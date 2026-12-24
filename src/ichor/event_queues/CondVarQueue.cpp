#include <csignal>
#include <mutex>
#include <utility>
#include <ichor/event_queues/CondVarQueue.h>
#include <ichor/DependencyManager.h>
#include <ichor/ScopeGuard.h>

namespace Ichor::v1::Detail {
    extern std::atomic<bool> sigintQuit;
    extern std::atomic<bool> registeredSignalHandler;
    void on_sigint([[maybe_unused]] int sig);
}

namespace Ichor {
    CondVarQueue::CondVarQueue() = default;
    CondVarQueue::CondVarQueue(uint64_t quitTimeoutMs, bool spinlock) : _spinlock(spinlock), _quitTimeoutMs(quitTimeoutMs) {
    }

    CondVarQueue::~CondVarQueue() {
        BaseEventQueue::stopDm();
        // Destroying an event can push a new one
        while(!_events.empty() || _hasOtherThreadEvents.load(std::memory_order_acquire)) {
            _events.clear();
            takeOtherThreadEvents();
        }

        if(v1::Detail::registeredSignalHandler) {
            if (::signal(SIGINT, SIG_DFL) == SIG_ERR) {
                fmt::print("Couldn't unset signal handler\n");
            }
        }
    }

    void CondVarQueue::pushEventInternal(std::unique_ptr<Event> &&event) {
        if(!event) [[unlikely]] {
#if ICHOR_EXCEPTIONS_ENABLED
            throw std::runtime_error("Pushing nullptr");
#else
            fmt::println("Pushing nullptr");
            std::terminate();
#endif
        }

        // TODO hardening
//#ifdef ICHOR_USE_HARDENING
//            if(originatingServiceId != 0 && _services.find(originatingServiceId) == _services.end()) [[unlikely]] {
//                std::terminate();
//            }
//#endif

        // Before the event can be handled, which subtracts it again
        _pendingEvents.fetch_add(1, std::memory_order_acq_rel);

        if(std::this_thread::get_id() == _threadId.load(std::memory_order_relaxed)) {
            _events.push(std::move(event));
            return;
        }

        bool wakeUp{};
        {
            std::scoped_lock const l(_otherThreadEventsMutex);
            _otherThreadEvents.push_back(std::move(event));
            _hasOtherThreadEvents.store(true, std::memory_order_release);
            wakeUp = std::exchange(_waiting, false);
        }
        // Without holding the mutex, the woken up thread needs it right away
        if(wakeUp) {
            _wakeup.notify_all();
        }
    }

    void CondVarQueue::takeOtherThreadEvents() {
        {
            std::scoped_lock const l(_otherThreadEventsMutex);
            _hasOtherThreadEvents.store(false, std::memory_order_relaxed);
            std::swap(_otherThreadEvents, _otherThreadEventsTaken);
        }

        for(auto &event : _otherThreadEventsTaken) {
            _events.push(std::move(event));
        }
        _otherThreadEventsTaken.clear();
    }

    void CondVarQueue::reserveEvents(uint64_t amount) {
        BaseEventQueue::reserveEvents(amount);
        _otherThreadEvents.reserve(amount);
        _otherThreadEventsTaken.reserve(amount);
    }

    bool CondVarQueue::empty() const noexcept {
        return _pendingEvents.load(std::memory_order_acquire) == 0;
    }

    uint64_t CondVarQueue::size() const noexcept {
        return _pendingEvents.load(std::memory_order_acquire);
    }

    bool CondVarQueue::hasBefore(std::chrono::steady_clock::time_point at) const noexcept {
        // How urgent the events of other threads are is only known once the event loop takes them
        return _events.hasBefore(at) || _hasOtherThreadEvents.load(std::memory_order_acquire);
    }

    bool CondVarQueue::is_running() const noexcept {
        return !_quit.load(std::memory_order_acquire);
    }

    ICHOR_CONST_FUNC_ATTR NameHashType CondVarQueue::get_queue_name_hash() const noexcept {
        return typeNameHash<CondVarQueue>();
    }

    bool CondVarQueue::start(bool captureSigInt) {
        if(captureSigInt && !Ichor::v1::Detail::registeredSignalHandler.exchange(true)) {
            if (::signal(SIGINT, Ichor::v1::Detail::on_sigint) == SIG_ERR) {
                fmt::println("Couldn't set signal");
                return false;
            }
        }

        _threadId.store(std::this_thread::get_id(), std::memory_order_relaxed);
        ScopeGuard const stopped{[this]() noexcept { _threadId.store({}, std::memory_order_relaxed); }};

        startDm();

        while(!shouldQuit()) [[likely]] {
            if(_hasOtherThreadEvents.load(std::memory_order_acquire)) {
                takeOtherThreadEvents();
            }
            shouldAddQuitEvent();
            continueQuit();

            if(_events.empty()) {
                waitForOtherThreads();
                continue;
            }

            auto evt = _events.pop();
            processEvent(evt);
            _pendingEvents.fetch_sub(1, std::memory_order_acq_rel);
        }

        stopDm();

        return true;
    }

    void CondVarQueue::waitForOtherThreads() {
        // Spinlock 10ms before going to sleep, improves latency in high workload cases at the expense of CPU usage
        if(_spinlock) {
            auto const start = std::chrono::steady_clock::now();
            while(std::chrono::steady_clock::now() < start + 10ms) {
                if(_hasOtherThreadEvents.load(std::memory_order_acquire)) {
                    return;
                }
            }
        }

        std::unique_lock l(_otherThreadEventsMutex);
        // Still holding the mutex until it is waiting, so a push either is seen here or sees this
        _waiting = _otherThreadEvents.empty();
        // Being woken up from another thread incurs a cost of ~0.4ms on my machine (see benchmarks/README.md for specs)
        _wakeup.wait_for(l, 500ms, [this]() { return !_otherThreadEvents.empty(); });
        _waiting = false; // after a timeout
    }

    bool CondVarQueue::shouldQuit() {
        bool const shouldQuit = v1::Detail::sigintQuit.load(std::memory_order_acquire);

//        INTERNAL_DEBUG("shouldQuit() {} {:L}", shouldQuit, (std::chrono::steady_clock::now() - _whenQuitEventWasSent).count());
        if (shouldQuit && _quitEventSent && std::chrono::steady_clock::now() - _whenQuitEventWasSent >= std::chrono::milliseconds(_quitTimeoutMs)) [[unlikely]] {
            _quit.store(true, std::memory_order_release);
        }

        return _quit.load(std::memory_order_acquire);
    }

    void CondVarQueue::shouldAddQuitEvent() {
        bool const shouldQuit = v1::Detail::sigintQuit.load(std::memory_order_acquire);

        if(shouldQuit && !_quitEventSent) {
            pushEvent<QuitEvent>(ServiceIdType{0});
            _quitEventSent = true;
            _whenQuitEventWasSent = std::chrono::steady_clock::now();
        }
    }

    void CondVarQueue::quit() {
        _quit.store(true, std::memory_order_release);
    }
}
