#include <csignal>
#include <mutex>
#include <utility>
#include <ichor/event_queues/CondVarQueue.h>
#include <ichor/DependencyManager.h>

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

        bool wakeUp{};
        {
            std::scoped_lock const l(_eventsMutex);
            _events.push(std::move(event));
            wakeUp = std::exchange(_waiting, false);
        }
        // Without holding the mutex, the woken up thread needs it right away
        if(wakeUp) {
            _wakeup.notify_all();
        }
    }

    bool CondVarQueue::empty() const noexcept {
        std::scoped_lock const l(_eventsMutex);
        return _events.empty() && !_processingEvt.load(std::memory_order_acquire);
    }

    uint64_t CondVarQueue::size() const noexcept {
        std::scoped_lock const l(_eventsMutex);
        return static_cast<uint64_t>(_events.size()) + _processingEvt.load(std::memory_order_acquire);
    }

    bool CondVarQueue::hasBefore(std::chrono::steady_clock::time_point at) const noexcept {
        std::scoped_lock const l(_eventsMutex);
        return _events.hasBefore(at);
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

        startDm();

        while(!shouldQuit()) [[likely]] {
            std::unique_lock l(_eventsMutex);
            while(!shouldQuit() && _events.empty()) {
                // Spinlock 10ms before going to sleep, improves latency in high workload cases at the expense of CPU usage
                if(_spinlock) {
                    l.unlock();
                    auto start = std::chrono::steady_clock::now();
                    while(std::chrono::steady_clock::now() < start + 10ms) {
                        l.lock();
                        if(!_events.empty()) {
                            goto spinlockBreak;
                        }
                        l.unlock();
                    }
                    l.lock();
                }
                // Being woken up from another thread incurs a cost of ~0.4ms on my machine (see benchmarks/README.md for specs)
                _wakeup.wait_for(l, 500ms, [this]() {
                    shouldAddQuitEvent();
                    // Still holding _eventsMutex until it is waiting, so a push either is seen here or sees this
                    _waiting = !shouldQuit() && _events.empty();
                    return !_waiting;
                });
                _waiting = false; // after a timeout
            }
            spinlockBreak:

            shouldAddQuitEvent();

            if(shouldQuit()) [[unlikely]] {
                break;
            }

            // Before the event leaves _events, otherwise empty() and size() on another thread can miss it in between
            _processingEvt.store(true, std::memory_order_release);
            auto evt = _events.pop();
            l.unlock();
            processEvent(evt);
            _processingEvt.store(false, std::memory_order_release);
        }

        stopDm();

        return true;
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
            // assume _eventsMutex is locked
            _events.push(std::make_unique<QuitEvent>(getNextEventId(), ServiceIdType{0}, Deadline::fromNow(DEFAULT_DEADLINE)));
            _quitEventSent = true;
            _whenQuitEventWasSent = std::chrono::steady_clock::now();
        }
    }

    void CondVarQueue::quit() {
        _quit.store(true, std::memory_order_release);
    }
}
