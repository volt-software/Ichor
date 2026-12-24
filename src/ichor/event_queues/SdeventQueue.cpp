#ifndef ICHOR_USE_SDEVENT
#error "Sdevent not enabled."
#endif

#include <ichor/Assert.h>
#include <ichor/event_queues/SdeventQueue.h>
#include <ichor/DependencyManager.h>
#include <ichor/dependency_management/InternalServiceLifecycleManager.h>
#include <sys/eventfd.h>
#include <mutex>

namespace Ichor::v1::Detail {
    extern std::atomic<bool> sigintQuit;
    extern std::atomic<bool> registeredSignalHandler;
    void on_sigint([[maybe_unused]] int sig);
}

namespace Ichor {
    SdeventQueue::SdeventQueue() : _eventfd(eventfd(0, EFD_NONBLOCK)) {
        _threadId = std::this_thread::get_id(); // re-set in functions below, because adding events when the queue isn't running yet cannot be done from another thread.
    }

    SdeventQueue::SdeventQueue(uint64_t quitTimeoutMs) : _eventfd(eventfd(0, EFD_NONBLOCK)), _quitTimeoutMs(quitTimeoutMs) {
        _threadId = std::this_thread::get_id(); // re-set in functions below, because adding events when the queue isn't running yet cannot be done from another thread.
    }

    SdeventQueue::~SdeventQueue() {
        if(_initializedSdevent.load(std::memory_order_acquire)) {
            stopDm();
            _events.clear();
            sd_event_unref(_eventQueue);
            sd_event_source_unref(_eventfdSource);
            sd_event_source_unref(_timerSource);
            sd_event_source_unref(_eventsSource);
            sd_event_source_unref(_quitSource);
        } else {
            close(_eventfd);
        }

        if(v1::Detail::registeredSignalHandler) {
            if (::signal(SIGINT, SIG_DFL) == SIG_ERR) {
                fmt::print("Couldn't unset signal handler\n");
            }
        }
    }

    void SdeventQueue::pushEventInternal(std::unique_ptr<Event> &&event) {
        if(!_initializedSdevent.load(std::memory_order_acquire)) [[unlikely]] {
#if ICHOR_EXCEPTIONS_ENABLED
            throw std::runtime_error("sdevent not initialized. Call createEventLoop or useEventLoop first.");
#else
            fmt::println("sdevent not initialized. Call createEventLoop or useEventLoop first.");
            std::terminate();
#endif
        }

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

        if(std::this_thread::get_id() != _threadId) [[unlikely]] {
            {
                std::scoped_lock const l(_otherThreadEventsMutex);
                _otherThreadEvents.push_back(std::move(event));
            }
            if(_hasOtherThreadEvents.exchange(true, std::memory_order_acq_rel)) {
                return;
            }

            uint64_t val = 1;
            if (write(_eventfd, &val, sizeof(val)) < 0) {
                fmt::println("write() failed, errno {}", errno);
                std::terminate();
            }
            return;
        }

        _events.push(std::move(event));
        scheduleNextEvent();
    }

    void SdeventQueue::reserveEvents(uint64_t amount) {
        BaseEventQueue::reserveEvents(amount);
        _otherThreadEvents.reserve(amount);
        _otherThreadEventsTaken.reserve(amount);
    }

    bool SdeventQueue::empty() const {
        if(!_initializedSdevent.load(std::memory_order_acquire)) [[unlikely]] {
#if ICHOR_EXCEPTIONS_ENABLED
            throw std::runtime_error("sdevent not initialized. Call createEventLoop or useEventLoop first.");
#else
            fmt::println("sdevent not initialized. Call createEventLoop or useEventLoop first.");
            std::terminate();
#endif
        }

        return _pendingEvents.load(std::memory_order_acquire) == 0;
    }

    uint64_t SdeventQueue::size() const {
        if(!_initializedSdevent.load(std::memory_order_acquire)) [[unlikely]] {
#if ICHOR_EXCEPTIONS_ENABLED
            throw std::runtime_error("sdevent not initialized. Call createEventLoop or useEventLoop first.");
#else
            fmt::println("sdevent not initialized. Call createEventLoop or useEventLoop first.");
            std::terminate();
#endif
        }

        return _pendingEvents.load(std::memory_order_acquire);
    }

    bool SdeventQueue::hasBefore(std::chrono::steady_clock::time_point at) const noexcept {
        // How urgent the events of other threads are is only known once the event loop takes them, which it does before handling the next event
        return _events.hasBefore(at) || _hasOtherThreadEvents.load(std::memory_order_acquire);
    }

    bool SdeventQueue::is_running() const noexcept {
        // TODO
        return !_quit.load(std::memory_order_acquire);
    }

    ICHOR_CONST_FUNC_ATTR NameHashType SdeventQueue::get_queue_name_hash() const noexcept {
        return typeNameHash<SdeventQueue>();
    }

    [[nodiscard]] sd_event* SdeventQueue::createEventLoop() {
        auto ret = sd_event_default(&_eventQueue);

        if(ret < 0) [[unlikely]] {
            fmt::println("sd_event_default() failed, ret {}", -ret);
            std::terminate();
        }

        registerEventFd();
        registerTimer();
        _threadId = std::this_thread::get_id();

        _initializedSdevent.store(true, std::memory_order_release);
        return _eventQueue;
    }

    void SdeventQueue::useEventLoop(sd_event *event) {
        sd_event_ref(event);
        _eventQueue = event;
        registerEventFd();
        registerTimer();
        _threadId = std::this_thread::get_id();
        _initializedSdevent.store(true, std::memory_order_release);
    }

    bool SdeventQueue::start(bool captureSigInt) {
        if(!_initializedSdevent.load(std::memory_order_acquire)) [[unlikely]] {
            fmt::println("SdeventQueue not initialized. Call createEventLoop or useEventLoop first.");
            return false;
        }

        if(std::this_thread::get_id() != _threadId) [[unlikely]] {
            fmt::println("Creation of ring and start() have to be on the same thread.");
            std::terminate();
        }

        if(captureSigInt && !Ichor::v1::Detail::registeredSignalHandler.exchange(true)) {
            if (::signal(SIGINT, Ichor::v1::Detail::on_sigint) == SIG_ERR) {
                fmt::println("Couldn't set signal");
                return false;
            }
        }

        addInternalServiceManager(std::make_unique<v1::Detail::InternalServiceLifecycleManager<ISdeventQueue>>(this));

        startDm();

        return true;
    }

    bool SdeventQueue::shouldQuit() {
        // Not stored in _quit: that is for quit(), which otherwise thinks that it was already called
        return _quit.load(std::memory_order_acquire) ||
            (_quitEventSent && std::chrono::steady_clock::now() - _whenQuitEventWasSent >= std::chrono::milliseconds(_quitTimeoutMs));
    }

    void SdeventQueue::checkQuit() {
        if(v1::Detail::sigintQuit.load(std::memory_order_acquire) && !_quitEventSent) [[unlikely]] {
            _quitEventSent = true;
            _whenQuitEventWasSent = std::chrono::steady_clock::now();
            pushEvent<QuitEvent>(ServiceIdType{0});
        }

        if(shouldQuit()) [[unlikely]] {
            quit();
        } else {
            continueQuit();
        }
    }

    void SdeventQueue::quit() {
        ICHOR_ASSERT(&_dm == v1::Detail::_local_dm, "quit() called from another thread than the one running the queue");
        bool expected{};
        if(!_quit.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
            return; // already handled
        }

        int ret = sd_event_add_defer(_eventQueue, &_quitSource, [](sd_event_source *, void *userdata) {
            auto *q = static_cast<SdeventQueue*>(userdata);

            sd_event_exit(q->_eventQueue, 0);
            q->stopDm();

            return 0;
        }, this);

        if(ret < 0) [[unlikely]] {
            fmt::println("sd_event_add_defer() failed, ret {}", -ret);
            std::terminate();
        }
        // With the same priority as everything else: with a lower one, another source that is always ready would keep this from ever happening
    }

    void SdeventQueue::registerEventFd() {
        int ret = sd_event_add_io(_eventQueue, &_eventfdSource, _eventfd, EPOLLIN,
                                  [](sd_event_source *s, int fd, uint32_t revents, void *userdata) {
                                      uint64_t val{};
                                      auto *q = static_cast<SdeventQueue*>(userdata);

                                      // Before taking the events: a push after this makes the eventfd readable again
                                      auto n = ::read(fd, &val, sizeof(val));
                                      if (n < 0) [[unlikely]] {
                                          if (errno == EINTR) {
                                              n = 0;
                                          }
                                      }

                                      // Not only takes the events: other threads that keep pushing would get every other turn of the event loop
                                      q->handleNextEvent();

                                      return static_cast<int>(n);
                                  }, this);

        if (ret < 0) [[unlikely]] {
            fmt::println("sd_event_add_io() failed, ret {}", -ret);
            std::terminate();
        }

        ret = sd_event_source_set_io_fd_own(_eventfdSource, true);

        if (ret < 0) [[unlikely]] {
            fmt::println("sd_event_source_set_io_fd_own() failed, ret {}", -ret);
            std::terminate();
        }
    }

    void SdeventQueue::registerTimer() {
        constexpr int delayUs = 500'000;
        // check if loop should quit every 500 ms
        int ret = sd_event_add_time(_eventQueue, &_timerSource, CLOCK_MONOTONIC, 0, 0,
                                  [](sd_event_source *s, uint64_t, void *userdata) {
                                      auto *q = reinterpret_cast<SdeventQueue*>(userdata);
                                      q->checkQuit();
                                      // From now: the first time was 0, long ago
                                      sd_event_source_set_time_relative(s, delayUs);
                                      // Time sources only go off once by default
                                      return sd_event_source_set_enabled(s, SD_EVENT_ONESHOT);
                                  }, this);

        if (ret < 0) [[unlikely]] {
            fmt::println("sd_event_add_io() failed, ret {}", -ret);
            std::terminate();
        }
    }

    void SdeventQueue::takeOtherThreadEvents() {
        // Cleared before taking the events: a push after this writes to the eventfd again, a push before it is taken below.
        _hasOtherThreadEvents.store(false, std::memory_order_release);
        {
            std::scoped_lock const l(_otherThreadEventsMutex);
            std::swap(_otherThreadEvents, _otherThreadEventsTaken);
        }

        for(auto &event : _otherThreadEventsTaken) {
            _events.push(std::move(event));
        }
        _otherThreadEventsTaken.clear();
    }

    void SdeventQueue::scheduleNextEvent() {
        if(_eventsSource != nullptr || _events.empty()) {
            return;
        }

        // A new source for every event. The event loop dispatches the source that has been pending the longest, and a defer source that gets enabled
        // again counts as pending since it was created: the other sources of the event loop would never get their turn.
        int const ret = sd_event_add_defer(_eventQueue, &_eventsSource, [](sd_event_source *, void *userdata) {
            static_cast<SdeventQueue*>(userdata)->handleNextEvent();
            return 0;
        }, this);

        // -ESTALE: the event loop has finished and doesn't handle anything anymore
        if (ret < 0 && ret != -ESTALE) [[unlikely]] {
            fmt::println("sd_event_add_defer() failed, ret {}", -ret);
            std::terminate();
        }
    }

    void SdeventQueue::handleNextEvent() {
        // One event at a time, so that the other sources of the event loop get their turn in between and a more urgent event goes first
        // Called for the eventfd, there can still be one that wasn't dispatched yet
        _eventsSource = sd_event_source_unref(_eventsSource);

        checkQuit();
        // Not left to the eventfd: these can be more urgent, and other threads that keep pushing would keep the event loop busy with only that
        if(_hasOtherThreadEvents.load(std::memory_order_acquire)) {
            takeOtherThreadEvents();
        }
        if(_events.empty()) {
            return;
        }
        auto event = _events.pop();
        scheduleNextEvent();

#if ICHOR_EXCEPTIONS_ENABLED
        try {
#endif
            processEvent(event);

#if ICHOR_EXCEPTIONS_ENABLED
        } catch(const std::exception &ex) {
            fmt::print("Encountered exception: \"{}\", quitting\n", ex.what());
            quit();
        } catch(...) {
            fmt::print("Encountered unknown exception, quitting\n");
            quit();
        }
#endif
        _pendingEvents.fetch_sub(1, std::memory_order_acq_rel);
    }

    v1::NeverNull<sd_event *> SdeventQueue::getLoop() noexcept {
        return _eventQueue;
    }
}
