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

    SdeventQueue::SdeventQueue(uint64_t unused) : _eventfd(eventfd(0, EFD_NONBLOCK)) {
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

            uint64_t val = 1;
            if (write(_eventfd, &val, sizeof(val)) < 0) {
                fmt::println("write() failed, errno {}", errno);
                std::terminate();
            }
            return;
        }

        _events.push(std::move(event));
        enableEventsSource();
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
        if(_events.hasBefore(at)) {
            return true;
        }
        // The event loop takes these before it handles the next event
        std::scoped_lock const l(_otherThreadEventsMutex);
        return !_otherThreadEvents.empty();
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
        registerEventsSource();
        _threadId = std::this_thread::get_id();

        _initializedSdevent.store(true, std::memory_order_release);
        return _eventQueue;
    }

    void SdeventQueue::useEventLoop(sd_event *event) {
        sd_event_ref(event);
        _eventQueue = event;
        registerEventFd();
        registerTimer();
        registerEventsSource();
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

        // this capture currently has no way to wake all queues. Multimap f.e. polls sigintQuit, but with sdevent the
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
        bool const shouldQuit = v1::Detail::sigintQuit.load(std::memory_order_acquire);

        if (shouldQuit) [[unlikely]] {
            _quit.store(true, std::memory_order_release);
        }

        return _quit.load(std::memory_order_acquire);
    }

    void SdeventQueue::quit() {
        ICHOR_ASSERT(&_dm == v1::Detail::_local_dm, "quit() called from another thread than the one running the queue");
        bool expected{};
        if(!_quit.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
            return; // already handled
        }

        sd_event_source *src{};
        int ret = sd_event_add_defer(_eventQueue, &src, [](sd_event_source *source, void *userdata) {
            auto *q = reinterpret_cast<SdeventQueue*>(userdata);

            sd_event_exit(q->_eventQueue, 0);
            sd_event_source_unref(source);

            q->stopDm();

            return 0;
        }, this);

        if(ret < 0) [[unlikely]] {
            // memory leak because event.release()
            fmt::println("sd_event_add_defer() failed, ret {}", -ret);
            std::terminate();
        }

        sd_event_source_set_priority(src, std::numeric_limits<int64_t>::max());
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

                                      std::vector<std::unique_ptr<Event>> events{};
                                      {
                                          std::scoped_lock const l(q->_otherThreadEventsMutex);
                                          events.swap(q->_otherThreadEvents);
                                      }
                                      for(auto &event : events) {
                                          q->_events.push(std::move(event));
                                          q->enableEventsSource();
                                      }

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

        // Before _eventsSource, which would otherwise first handle another event that can be less urgent than the ones from other threads
        ret = sd_event_source_set_priority(_eventfdSource, SD_EVENT_PRIORITY_NORMAL - 1);

        if (ret < 0) [[unlikely]] {
            fmt::println("sd_event_source_set_priority() failed, ret {}", -ret);
            std::terminate();
        }
    }

    void SdeventQueue::registerTimer() {
        constexpr int delayUs = 500'000;
        // check if loop should quit every 500 ms
        int ret = sd_event_add_time(_eventQueue, &_timerSource, CLOCK_MONOTONIC, 0, 0,
                                  [](sd_event_source *s, uint64_t usec, void *userdata) {
                                      auto *q = reinterpret_cast<SdeventQueue*>(userdata);
                                      if(q->shouldQuit()) {
                                          q->quit();
                                      }
                                      sd_event_source_set_time(s, usec + delayUs);
                                      return 0;
                                  }, this);

        if (ret < 0) [[unlikely]] {
            fmt::println("sd_event_add_io() failed, ret {}", -ret);
            std::terminate();
        }
    }

    void SdeventQueue::registerEventsSource() {
        // Handles one event at a time, so that the other sources of the event loop get their turn in between and a more urgent event goes first
        int ret = sd_event_add_defer(_eventQueue, &_eventsSource, [](sd_event_source *, void *userdata) {
            auto *q = static_cast<SdeventQueue*>(userdata);

            if(q->shouldQuit()) [[unlikely]] {
                q->quit();
            }

            if(q->_events.empty()) {
                return 0;
            }
            auto event = q->_events.pop();
            if(!q->_events.empty()) {
                q->enableEventsSource();
            }

#if ICHOR_EXCEPTIONS_ENABLED
            try {
#endif
                q->processEvent(event);

#if ICHOR_EXCEPTIONS_ENABLED
            } catch(const std::exception &ex) {
                fmt::print("Encountered exception: \"{}\", quitting\n", ex.what());
                q->quit();
            } catch(...) {
                fmt::print("Encountered unknown exception, quitting\n");
                q->quit();
            }
#endif
            q->_pendingEvents.fetch_sub(1, std::memory_order_acq_rel);

            return 0;
        }, this);

        if (ret < 0) [[unlikely]] {
            fmt::println("sd_event_add_defer() failed, ret {}", -ret);
            std::terminate();
        }

        // sd_event_add_defer() enables it
        ret = sd_event_source_set_enabled(_eventsSource, SD_EVENT_OFF);

        if (ret < 0) [[unlikely]] {
            fmt::println("sd_event_source_set_enabled() failed, ret {}", -ret);
            std::terminate();
        }
    }

    void SdeventQueue::enableEventsSource() {
        // After an exit was requested the loop doesn't handle anything anymore, and refuses this
        int const ret = sd_event_source_set_enabled(_eventsSource, SD_EVENT_ONESHOT);

        if (ret < 0 && ret != -ESTALE) [[unlikely]] {
            fmt::println("sd_event_source_set_enabled() failed, ret {}", -ret);
            std::terminate();
        }
    }

    v1::NeverNull<sd_event *> SdeventQueue::getLoop() noexcept {
        return _eventQueue;
    }
}
