#pragma once

#include <ichor/Assert.h>
#include <utility>
#include <vector>
#include <memory>
#include <chrono>
#include <atomic>
#include <map>
#include <span>
#include <ichor/interfaces/IFrameworkLogger.h>
#include <ichor/dependency_management/AdvancedService.h>
#include <ichor/events/InternalEvents.h>
#include <ichor/coroutines/IGenerator.h>
#include <ichor/coroutines/AsyncGenerator.h>
#include <ichor/dependency_management/ILifecycleManager.h>
#include <ichor/dependency_management/DependencyLifecycleManager.h>
#include <ichor/dependency_management/LifecycleManager.h>
#include <ichor/coroutines/AsyncManualResetEvent.h>
#include <ichor/Callbacks.h>
#include <ichor/dependency_management/DependencyRegistrations.h>
#include <ichor/dependency_management/ConstructorInjectionService.h>
#include <ichor/dependency_management/DependencyTrackers.h>
#include <ichor/stl/ServiceProtectedPointer.h>
#include <fmt/base.h>

using namespace std::chrono_literals;

namespace Ichor {
    class CommunicationChannel;
    class BaseEventQueue;
    struct RunFunctionEvent;
    struct RunFunctionEventAsync;

    // Moved here from InternalEvents.h to prevent circular includes
    /// Used to prevent modifying the _services container while iterating over it through f.e. DependencyOnline()
    struct InsertServiceEvent final : public Event {
        ICHOR_UNIQUE_PTR_CONSTEXPR InsertServiceEvent(uint64_t _id, ServiceIdType _originatingService, Deadline _deadline, std::unique_ptr<ILifecycleManager> _mgr) noexcept : Event(_id, _originatingService, _deadline), mgr(std::move(_mgr)) {}
        ICHOR_UNIQUE_PTR_CONSTEXPR ~InsertServiceEvent() final = default;

        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr std::string_view get_name() const noexcept final {
            return NAME;
        }
        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr NameHashType get_type() const noexcept final {
            return TYPE;
        }

        std::unique_ptr<ILifecycleManager> mgr;
        static constexpr NameHashType TYPE = typeNameHash<InsertServiceEvent>();
        static constexpr std::string_view NAME = typeName<InsertServiceEvent>();
    };

    struct EventWaiter final {
        explicit EventWaiter(ServiceIdType _waitingSvcId, uint64_t _eventType) : waitingSvcId(_waitingSvcId), eventType(_eventType) {
            events.emplace_back(_eventType, std::make_unique<AsyncManualResetEvent>());
        }
        EventWaiter(const EventWaiter &) = delete;
        EventWaiter(EventWaiter &&o) noexcept = default;
        EventWaiter& operator=(EventWaiter const &) = delete;
        EventWaiter& operator=(EventWaiter&&) = default;
        ~EventWaiter() = default;

        std::vector<std::pair<uint64_t, std::unique_ptr<AsyncManualResetEvent>>> events{};
        ServiceIdType waitingSvcId;
        uint64_t eventType;
    };

    /// The service that pushed an awaited event and the event's type, what a coalesced push looks for
    struct EventWaiterKey final {
        ServiceIdType serviceId;
        uint64_t eventType;

        bool operator==(EventWaiterKey const &) const noexcept = default;
    };

    struct EventWaiterKeyHash final {
        using is_avalanching = void;

        auto operator()(EventWaiterKey const &x) const noexcept -> uint64_t {
            // eventType is already a hash
            return ankerl::unordered_dense::detail::wyhash::hash(x.serviceId.value) ^ x.eventType;
        }
    };

    class [[nodiscard]] DependencyManager final {
    private:
        explicit DependencyManager(IEventQueue &eventQueue);
    public:
        // Non-allocating view over dependents of a service (IService const*), resolved lazily from IDs.
        struct DependentServicesView {
            using value_type = v1::NeverNull<IService const *>;

            struct iterator {
                using value_type = v1::NeverNull<IService const *>;
                using difference_type = std::ptrdiff_t;
                using iterator_category = std::forward_iterator_tag;

                iterator() noexcept : _dm(nullptr), _dependees(nullptr) {}
                iterator(DependencyManager const *dm,
                            unordered_set<ServiceIdType, ServiceIdHash> const *dependees,
                            unordered_set<ServiceIdType, ServiceIdHash>::const_iterator it) noexcept
                        : _dm(dm), _dependees(dependees), _it(std::move(it)) {
                    advanceToValid();
                }

                value_type operator*() const noexcept {
                    // assume valid (advanceToValid guarantees _it points to existing service)
                    auto svc = _dm->getIService(*_it);
                    // never-null because advanceToValid filtered missing entries
                    return *svc;
                }

                iterator &operator++() noexcept {
                    if (_it != _dependees->cend()) {
                        ++_it;
                        advanceToValid();
                    }
                    return *this;
                }

                friend bool operator==(iterator const &a, iterator const &b) noexcept {
                    return a._it == b._it && a._dependees == b._dependees && a._dm == b._dm;
                }
                friend bool operator!=(iterator const &a, iterator const &b) noexcept { return !(a == b); }

            private:
                void advanceToValid() noexcept {
                    if(_dependees == nullptr) {
                        return;
                    }
                    while (_it != _dependees->cend()) {
                        auto maybe = _dm->getIService(*_it);
                        if (maybe) {
                            break;
                        }
                        ++_it;
                    }
                }

                DependencyManager const *_dm;
                unordered_set<ServiceIdType, ServiceIdHash> const *_dependees;
                unordered_set<ServiceIdType, ServiceIdHash>::const_iterator _it{};
            };

            [[nodiscard]] ICHOR_PURE_FUNC_ATTR iterator begin() const noexcept {
                if(_dependees == nullptr) {
                    return iterator{}; // default equals default end
                }
                return iterator{_dm, _dependees, _dependees->cbegin()};
            }
            [[nodiscard]] ICHOR_PURE_FUNC_ATTR iterator end() const noexcept {
                if(_dependees == nullptr) {
                    return iterator{};
                }
                return iterator{_dm, _dependees, _dependees->cend()};
            }
            [[nodiscard]] ICHOR_PURE_FUNC_ATTR bool empty() const noexcept { return begin() == end(); }

            DependencyManager const *_dm{};
            unordered_set<ServiceIdType, ServiceIdHash> const *_dependees{};
        };

        // Non-allocating view over dependency trackers (DependencyTrackerKey) for a given service id.
        struct TrackersView {
            using value_type = DependencyTrackerKey;
            using map_type = unordered_map<DependencyTrackerKey, std::vector<DependencyTrackerInfo>, DependencyTrackerKeyHash, std::equal_to<>>;

            struct iterator {
                using value_type = DependencyTrackerKey;
                using difference_type = std::ptrdiff_t;
                using iterator_category = std::forward_iterator_tag;

                iterator() noexcept : _map(nullptr), _svcId(ServiceIdType{0}) {}
                iterator(map_type const *map,
                         ServiceIdType svcId,
                         map_type::const_iterator it) noexcept
                        : _map(map), _svcId(svcId), _it(std::move(it)) {
                    advanceToValid();
                }

                value_type operator*() const noexcept {
                    return _it->first; // copy lightweight key
                }

                iterator &operator++() noexcept {
                    if (_it != _map->cend()) {
                        ++_it;
                        advanceToValid();
                    }
                    return *this;
                }

                friend bool operator==(iterator const &a, iterator const &b) noexcept {
                    return a._it == b._it && a._map == b._map && a._svcId == b._svcId;
                }
                friend bool operator!=(iterator const &a, iterator const &b) noexcept { return !(a == b); }

            private:
                void advanceToValid() noexcept {
                    if(_map == nullptr) {
                        return;
                    }
                    while (_it != _map->cend()) {
                        auto const &vec = _it->second;
                        bool found = false;
                        for (auto const &dti : vec) {
                            if (dti.svcId == _svcId) { found = true; break; }
                        }
                        if (found) {
                            break;
                        }
                        ++_it;
                    }
                }

                map_type const *_map;
                ServiceIdType _svcId;
                map_type::const_iterator _it{};
            };

            [[nodiscard]] ICHOR_PURE_FUNC_ATTR iterator begin() const noexcept {
                if(_map == nullptr) {
                    return iterator{};
                }
                return iterator{_map, _svcId, _map->cbegin()};
            }
            [[nodiscard]] ICHOR_PURE_FUNC_ATTR iterator end() const noexcept {
                if(_map == nullptr) {
                    return iterator{};
                }
                return iterator{_map, _svcId, _map->cend()};
            }
            [[nodiscard]] ICHOR_PURE_FUNC_ATTR bool empty() const noexcept { return begin() == end(); }

            map_type const *_map{};
            ServiceIdType const _svcId{};
        };

        // Non-allocating view over all services in the manager.
        // Iterates over (serviceId, IService const*) pairs without copying.
        struct ServicesView {
            struct value_type {
                ServiceIdType first{};   // service id
                IService const *second{}; // non-owning; never-null when dereferenced via iterator
            };

            using map_type = unordered_map<ServiceIdType, std::unique_ptr<ILifecycleManager>, ServiceIdHash>;

            struct iterator {
                using difference_type = std::ptrdiff_t;
                using iterator_category = std::forward_iterator_tag;
                using value_type = ServicesView::value_type;

                iterator() noexcept : _map(nullptr) {}
                iterator(map_type const *map, map_type::const_iterator it) noexcept : _map(map), _it(std::move(it)) {
                    advance();
                }

                value_type &operator*() noexcept { return _current; }
                value_type const &operator*() const noexcept { return _current; }
                value_type *operator->() noexcept { return &_current; }
                value_type const *operator->() const noexcept { return &_current; }

                iterator &operator++() noexcept {
                    if (_map != nullptr && _it != _map->cend()) {
                        ++_it;
                        advance();
                    }
                    return *this;
                }

                friend bool operator==(iterator const &a, iterator const &b) noexcept {
                    return a._map == b._map && a._it == b._it;
                }
                friend bool operator!=(iterator const &a, iterator const &b) noexcept { return !(a == b); }

            private:
                void advance() noexcept {
                    if (_map == nullptr) {
                        return;
                    }
                    if (_it != _map->cend()) {
                        _current.first = _it->first;
                        _current.second = _it->second->getIService();
                    }
                }

                map_type const *_map;
                map_type::const_iterator _it{};
                value_type _current{};
            };

            [[nodiscard]] ICHOR_PURE_FUNC_ATTR iterator begin() const noexcept {
                if (_map == nullptr) {
                    return iterator{};
                }
                return iterator{_map, _map->cbegin()};
            }
            [[nodiscard]] ICHOR_PURE_FUNC_ATTR iterator end() const noexcept {
                if (_map == nullptr) {
                    return iterator{};
                }
                return iterator{_map, _map->cend()};
            }
            [[nodiscard]] ICHOR_PURE_FUNC_ATTR bool empty() const noexcept { return begin() == end(); }

            [[nodiscard]] ICHOR_PURE_FUNC_ATTR size_t size() const noexcept { return _map == nullptr ? 0 : _map->size(); }
            [[nodiscard]] ICHOR_PURE_FUNC_ATTR iterator find(ServiceIdType id) const noexcept {
                if (_map == nullptr) {
                    return iterator{};
                }
                return iterator{_map, _map->find(id)};
            }

            map_type const *_map{};
        };

        /// DANGEROUS COPY, EFFECTIVELY MAKES A NEW MANAGER AND STARTS OVER!!
        /// Only implemented so that the manager can be easily used in STL containers before anything is using it.
        [[deprecated("DANGEROUS COPY, EFFECTIVELY MAKES A NEW MANAGER AND STARTS OVER!! The moved-from manager cannot be registered with a CommunicationChannel, or UB occurs.")]]
        DependencyManager(const DependencyManager& other) : _eventQueue(other._eventQueue) {
            ICHOR_ASSERT_ALWAYS(!other._started.load(std::memory_order_acquire), "copying a DependencyManager that has already been started");
        };

        // An implementation would be very thread un-safe. Moving the event queue would require no modification by any thread.
        DependencyManager(DependencyManager&&) = delete;
        DependencyManager& operator=(const DependencyManager&) = delete;
        DependencyManager& operator=(DependencyManager&&) = delete;

        ~DependencyManager() {
            stop();
        }

        template<DerivedTemplated<AdvancedService> Impl, typename... Interfaces>
        // msvc compiler bug, see https://developercommunity.visualstudio.com/t/c20-Friend-definition-of-class-with-re/10197302
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires ImplementsAll<Impl, Interfaces...>
#endif
        v1::ServiceProtectedPointer<Impl> createServiceManager() {
            return internalCreateServiceManager<Impl, Impl, Interfaces...>(Properties{}, ServiceMeta{});
        }

        template<DerivedTemplated<AdvancedService> Impl, typename... Interfaces>
        // msvc compiler bug, see https://developercommunity.visualstudio.com/t/c20-Friend-definition-of-class-with-re/10197302
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires ImplementsAll<Impl, Interfaces...>
#endif
        v1::ServiceProtectedPointer<Impl> createServiceManager(Properties&& properties, RelativeDeadline deadline = DEFAULT_DEADLINE) {
            return internalCreateServiceManager<Impl, Impl, Interfaces...>(std::forward<Properties>(properties), ServiceMeta{}, deadline);
        }

        /// Creates a service with metadata: labels other services select it by, and/or a filter for which services it is offered to. The properties
        /// can be left out. (Those overloads deduce the type of meta, so that a {} argument still means Properties.)
        template<DerivedTemplated<AdvancedService> Impl, typename... Interfaces>
        // msvc compiler bug, see https://developercommunity.visualstudio.com/t/c20-Friend-definition-of-class-with-re/10197302
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires ImplementsAll<Impl, Interfaces...>
#endif
        v1::ServiceProtectedPointer<Impl> createServiceManager(Properties&& properties, ServiceMeta&& meta, RelativeDeadline deadline = DEFAULT_DEADLINE) {
            return internalCreateServiceManager<Impl, Impl, Interfaces...>(std::forward<Properties>(properties), std::move(meta), deadline);
        }

        template<DerivedTemplated<AdvancedService> Impl, typename... Interfaces>
        // msvc compiler bug, see https://developercommunity.visualstudio.com/t/c20-Friend-definition-of-class-with-re/10197302
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires ImplementsAll<Impl, Interfaces...>
#endif
        v1::ServiceProtectedPointer<Impl> createServiceManager(std::same_as<ServiceMeta> auto&& meta, RelativeDeadline deadline = DEFAULT_DEADLINE) {
            return internalCreateServiceManager<Impl, Impl, Interfaces...>(Properties{}, std::forward<decltype(meta)>(meta), deadline);
        }

        /// Creates a service with typed configuration: it declares `using Config = ...;` and is constructed with
        /// Impl(DependencyRegister&, Properties, Config), or Impl(Properties, Config) without dependencies.
        template<DerivedTemplated<AdvancedService> Impl, typename... Interfaces>
        // msvc compiler bug, see https://developercommunity.visualstudio.com/t/c20-Friend-definition-of-class-with-re/10197302
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires ImplementsAll<Impl, Interfaces...> && HasConfig<Impl>
#endif
        v1::ServiceProtectedPointer<Impl> createServiceManager(typename Impl::Config config, Properties&& properties = {}, RelativeDeadline deadline = DEFAULT_DEADLINE) {
            return internalCreateServiceManager<Impl, Impl, Interfaces...>(std::forward<Properties>(properties), ServiceMeta{}, deadline, std::move(config));
        }

        template<DerivedTemplated<AdvancedService> Impl, typename... Interfaces>
        // msvc compiler bug, see https://developercommunity.visualstudio.com/t/c20-Friend-definition-of-class-with-re/10197302
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires ImplementsAll<Impl, Interfaces...> && HasConfig<Impl>
#endif
        v1::ServiceProtectedPointer<Impl> createServiceManager(typename Impl::Config config, std::same_as<ServiceMeta> auto&& meta, RelativeDeadline deadline = DEFAULT_DEADLINE) {
            return internalCreateServiceManager<Impl, Impl, Interfaces...>(Properties{}, std::forward<decltype(meta)>(meta), deadline, std::move(config));
        }

        template<DerivedTemplated<AdvancedService> Impl, typename... Interfaces>
        // msvc compiler bug, see https://developercommunity.visualstudio.com/t/c20-Friend-definition-of-class-with-re/10197302
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires ImplementsAll<Impl, Interfaces...> && HasConfig<Impl>
#endif
        v1::ServiceProtectedPointer<Impl> createServiceManager(typename Impl::Config config, Properties&& properties, ServiceMeta&& meta, RelativeDeadline deadline = DEFAULT_DEADLINE) {
            return internalCreateServiceManager<Impl, Impl, Interfaces...>(std::forward<Properties>(properties), std::move(meta), deadline, std::move(config));
        }

        /// Creates a service that is only offered to requester, and that is stopped and removed when requester is removed.
        /// For services created on request of another one, such as a connection. A factory registered with registerFactory() gets this for the
        /// services it creates without asking.
        template<DerivedTemplated<AdvancedService> Impl, typename... Interfaces>
        // msvc compiler bug, see https://developercommunity.visualstudio.com/t/c20-Friend-definition-of-class-with-re/10197302
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires ImplementsAll<Impl, Interfaces...>
#endif
        v1::ServiceProtectedPointer<Impl> createServiceManagerFor(ServiceIdType requester, Properties&& properties, RelativeDeadline deadline = DEFAULT_DEADLINE) {
            Impl *svc = serviceOf(internalCreateServiceManager<Impl, Impl, Interfaces...>(std::forward<Properties>(properties), ServiceMeta{}, deadline));
            bindNewService(svc->getServiceId(), requester, nullptr, ServiceIdType{0});
            return v1::ServiceProtectedPointer<Impl>{svc};
        }

        template<typename Impl, typename... Interfaces>
        // msvc compiler bug, see https://developercommunity.visualstudio.com/t/c20-Friend-definition-of-class-with-re/10197302
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires ImplementsAll<Impl, Interfaces...>
#endif
        v1::ServiceProtectedPointer<IService> createServiceManagerFor(ServiceIdType requester, Properties&& properties, RelativeDeadline deadline = DEFAULT_DEADLINE) {
            IService *svc = serviceOf(createConstructorInjectorServiceManager<Impl, Interfaces...>(std::move(properties), deadline));
            bindNewService(svc->getServiceId(), requester, nullptr, ServiceIdType{0});
            return v1::ServiceProtectedPointer<IService>{svc};
        }

        template<typename Impl, typename... Interfaces>
        // msvc compiler bug, see https://developercommunity.visualstudio.com/t/c20-Friend-definition-of-class-with-re/10197302
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires ImplementsAll<Impl, Interfaces...>
#endif
        v1::ServiceProtectedPointer<IService> createServiceManager() {
            return createConstructorInjectorServiceManager<Impl, Interfaces...>(Properties{}, DEFAULT_DEADLINE);
        }

        template<typename Impl, typename... Interfaces>
        // msvc compiler bug, see https://developercommunity.visualstudio.com/t/c20-Friend-definition-of-class-with-re/10197302
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires ImplementsAll<Impl, Interfaces...>
#endif
        v1::ServiceProtectedPointer<IService> createServiceManager(Properties&& properties, RelativeDeadline deadline = DEFAULT_DEADLINE) {
            return createConstructorInjectorServiceManager<Impl, Interfaces...>(std::move(properties), deadline);
        }

        template<typename Impl, typename... Interfaces>
        // msvc compiler bug, see https://developercommunity.visualstudio.com/t/c20-Friend-definition-of-class-with-re/10197302
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires ImplementsAll<Impl, Interfaces...>
#endif
        v1::ServiceProtectedPointer<IService> createServiceManager(Properties&& properties, ServiceMeta&& meta, RelativeDeadline deadline = DEFAULT_DEADLINE) {
            return createConstructorInjectorServiceManager<Impl, Interfaces...>(std::move(properties), deadline, std::move(meta));
        }

        template<typename Impl, typename... Interfaces>
        // msvc compiler bug, see https://developercommunity.visualstudio.com/t/c20-Friend-definition-of-class-with-re/10197302
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires ImplementsAll<Impl, Interfaces...>
#endif
        v1::ServiceProtectedPointer<IService> createServiceManager(std::same_as<ServiceMeta> auto&& meta, RelativeDeadline deadline = DEFAULT_DEADLINE) {
            return createConstructorInjectorServiceManager<Impl, Interfaces...>(Properties{}, deadline, std::forward<decltype(meta)>(meta));
        }

        template<typename Impl, typename... Interfaces>
        // msvc compiler bug, see https://developercommunity.visualstudio.com/t/c20-Friend-definition-of-class-with-re/10197302
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires ImplementsAll<Impl, Interfaces...>
#endif
        v1::ServiceProtectedPointer<IService> createConstructorInjectorServiceManager(Properties&& properties, RelativeDeadline deadline = DEFAULT_DEADLINE, ServiceMeta&& meta = {}) {
            return internalCreateServiceManager<ConstructorInjectionService<Impl>, IService, Interfaces...>(std::move(properties), std::move(meta), deadline);
        }

        /// Adds changes to the properties (settings) of service id, replacing those with the same keys, and calls its onPropertiesChanged(). It happens
        /// in an UpdatePropertiesEvent on the event loop of this DependencyManager, so this can be called from any thread.
        void updateProperties(ServiceIdType id, Properties changes, RelativeDeadline deadline = DEFAULT_DEADLINE) {
            _eventQueue.pushEventWithDeadline<UpdatePropertiesEvent>(id, deadline, id, std::move(changes));
        }

        /// Gives service id, an Impl, a new Config: calls its `void onConfigChanged(Config)`, which has to be public. It happens in an
        /// UpdateConfigEvent on the event loop of this DependencyManager, so this can be called from any thread.
        template <TakesConfigAtRunTime Impl>
        void updateConfig(ServiceIdType id, typename Impl::Config config, RelativeDeadline deadline = DEFAULT_DEADLINE) {
            _eventQueue.pushEventWithDeadline<UpdateConfigEvent>(id, deadline, id, Ichor::v1::make_unformattable_any<typename Impl::Config>(std::move(config)));
        }

        /// Push event into event loop, to be handled within the specified time, and wait until it has been handled
        /// \tparam EventT Type of event to push, has to derive from Event
        /// \tparam Args auto-deducible arguments for EventT constructor
        /// \param originatingServiceId service that is pushing the event
        /// \param deadline how long from when it is pushed the event should be handled
        /// \param coalesce on true: if event of given type and originatingServiceId is already being awaited on somewhere, await on that one instead of creating a new event
        /// \param args arguments for EventT constructor
        /// \return event id (can be used in completion/error handlers)
        template <typename EventT, typename... Args>
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires Derived<EventT, Event>
#endif
        Task<void> pushEventWithDeadlineAsync(ServiceIdType originatingServiceId, RelativeDeadline deadline, bool coalesce, Args&&... args) {
            if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                if (this != v1::Detail::_local_dm) [[unlikely]] {
                    ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
                    std::terminate();
                }
            }
            static_assert(EventT::TYPE == typeNameHash<EventT>(), "Event typeNameHash wrong");
            static_assert(EventT::NAME == typeName<EventT>(), "Event typeName wrong");
            static_assert(!std::is_same_v<EventT, QuitEvent>, "QuitEvent cannot be used in an async manner");
            static_assert(!std::is_same_v<EventT, RemoveEventHandlerEvent>, "RemoveEventHandlerEvent cannot be used in an async manner");
            static_assert(!std::is_same_v<EventT, RemoveEventInterceptorEvent>, "RemoveEventInterceptorEvent cannot be used in an async manner");
            static_assert(!std::is_same_v<EventT, AddTrackerEvent>, "AddTrackerEvent cannot be used in an async manner");
            static_assert(!std::is_same_v<EventT, RemoveTrackerEvent>, "RemoveTrackerEvent cannot be used in an async manner");
            static_assert(!std::is_same_v<EventT, ContinuableEvent>, "ContinuableEvent cannot be used in an async manner");
            static_assert(!std::is_same_v<EventT, ContinuableStartEvent>, "ContinuableStartEvent cannot be used in an async manner");
            static_assert(!std::is_same_v<EventT, DependencyRequestEvent>, "DependencyRequestEvent cannot be used in an async manner");
            static_assert(!std::is_same_v<EventT, DependencyUndoRequestEvent>, "DependencyUndoRequestEvent cannot be used in an async manner");
            static_assert(!std::is_same_v<EventT, ReconcileEvent>, "ReconcileEvent cannot be used in an async manner");

            if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                if (originatingServiceId != ServiceIdType{0} && _services.find(originatingServiceId) == _services.end()) [[unlikely]] {
                    ICHOR_EMERGENCY_LOG2(_logger, "Trying to push event with unknown service id {}.", originatingServiceId);
                    std::terminate();
                }
            }

            if(coalesce) {
                if(auto *existing = coalescedEventWaiter(originatingServiceId, EventT::TYPE); existing != nullptr) {
                    co_await *existing;
                    co_return;
                }
            }

            uint64_t eventId = _eventQueue.getNextEventId();
            _eventQueue.pushEventInternal(std::unique_ptr<Event>{new EventT(eventId, originatingServiceId, Deadline::fromNow(deadline), std::forward<Args>(args)...)});
            INTERNAL_DEBUG("pushEventWithDeadlineAsync {}:{} {}", eventId, typeName<EventT>(), originatingServiceId);
            co_await addEventWaiter(eventId, originatingServiceId, EventT::TYPE);
            co_return;
        }

        template <typename Interface, typename Impl>
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        // Not concepts: clang 23+ checks access in a concept from the concept's context, which breaks services that keep these functions private and befriend DependencyManager.
        requires requires(Impl impl, v1::AlwaysNull<Interface*> svc, DependencyRequestEvent const &reqEvt, DependencyUndoRequestEvent const &reqUndoEvt) {
            { impl.handleDependencyRequest(svc, reqEvt) } -> std::same_as<AsyncGenerator<IchorBehaviour>>;
            { impl.handleDependencyUndoRequest(svc, reqUndoEvt) } -> std::same_as<AsyncGenerator<IchorBehaviour>>;
        }
#endif
        [[nodiscard]]
        /// Register handlers for when dependencies get requested/unrequested
        /// \tparam Interface type of interface where dependency is requested for (has to derive from Event)
        /// \tparam Impl type of class registering handler (auto-deducible)
        /// \param serviceId id of service registering handler
        /// \param impl class that is registering handler
        /// \return RAII handler, removes registration upon destruction
        DependencyTrackerRegistration registerDependencyTracker(Impl *impl, IService *self) {
            if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                if (this != v1::Detail::_local_dm) [[unlikely]] {
                    ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
                    std::terminate();
                }

                if(self->getServiceState() < ServiceState::STARTING || self->getServiceState() > ServiceState::ACTIVE) {
                    ICHOR_EMERGENCY_LOG1(_logger, "Cannot register tracker unless service is starting/started. Did you accidentally try registering inside an AdvancedService constructor? Try calling it in start() instead.");
                    std::terminate();
                }
            }
            DependencyTrackerInfo requestInfo{self->getServiceId(), std::function<AsyncGenerator<IchorBehaviour>(Event const &)>{[impl] (Event const &evt) -> AsyncGenerator<IchorBehaviour> {
                return impl->handleDependencyRequest(v1::AlwaysNull<Interface*>(), static_cast<DependencyRequestEvent const &>(evt));
            }}, std::function<AsyncGenerator<IchorBehaviour>(Event const &)>{[impl] (Event const &evt) -> AsyncGenerator<IchorBehaviour> {
                return impl->handleDependencyUndoRequest(v1::AlwaysNull<Interface*>(), static_cast<DependencyUndoRequestEvent const &>(evt));
            }}};

            addDependencyTracker(DependencyTrackerKey{typeName<Interface>(), typeNameHash<Interface>()}, std::move(requestInfo));

            _eventQueue.pushEventWithDeadline<AddTrackerEvent>(self->getServiceId(), std::min(INTERNAL_INSERT_SERVICE_DEADLINE, self->getServiceDeadline()), typeNameHash<Interface>());

            return DependencyTrackerRegistration(self->getServiceId(), typeNameHash<Interface>(), self->getServiceDeadline());
        }

        template <typename Interface, typename Impl>
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        // Not concepts: clang 23+ checks access in a concept from the concept's context, which breaks services that keep these functions private and befriend DependencyManager.
        requires requires(Impl impl, v1::AlwaysNull<Interface*> svc, FactoryRequest const &req) {
            { impl.createFor(svc, req) } -> std::same_as<tl::optional<ServiceIdType>>;
        }
#endif
        [[nodiscard]]
        /// Register impl as a factory of Interface: for services requesting Interface, Ichor asks impl.createFor(v1::AlwaysNull<Interface*>,
        /// FactoryRequest const &) to create one with createServiceManager() and return its id, or none to decline. Ichor offers it to that
        /// requester only, and stops and removes it when its last requester is removed, or when this registration goes away (when the factory
        /// stops). One per requester, unless impl has factoryKey(v1::AlwaysNull<Interface*>, FactoryRequest const &) -> tl::optional<Key>: then
        /// requests with the same key share one, and no key declines. Key needs equality and an ankerl::unordered_dense::hash.
        /// Call from start(), like registerDependencyTracker().
        /// \tparam Interface the interface the factory creates services of
        /// \tparam Impl type of the factory (auto-deducible)
        /// \param impl the factory
        /// \param self the factory's service
        /// \return RAII handler, removes the registration, and with it the created services, upon destruction
        DependencyTrackerRegistration registerFactory(Impl *impl, IService *self) {
            if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                if (this != v1::Detail::_local_dm) [[unlikely]] {
                    ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
                    std::terminate();
                }

                if(self->getServiceState() < ServiceState::STARTING || self->getServiceState() > ServiceState::ACTIVE) {
                    ICHOR_EMERGENCY_LOG1(_logger, "Cannot register a factory unless service is starting/started. Did you accidentally try registering inside an AdvancedService constructor? Try calling it in start() instead.");
                    std::terminate();
                }
            }

            auto createFn = [impl](FactoryRequest const &req) -> tl::optional<ServiceIdType> {
                return impl->createFor(v1::AlwaysNull<Interface*>(), req);
            };
            std::unique_ptr<v1::Detail::IFactoryState> state;
            if constexpr (requires(Impl &i, FactoryRequest const &req) { i.factoryKey(v1::AlwaysNull<Interface*>(), req); }) {
                auto keyFn = [impl](FactoryRequest const &req) {
                    return impl->factoryKey(v1::AlwaysNull<Interface*>(), req);
                };
                using Key = typename std::invoke_result_t<decltype(keyFn), FactoryRequest const &>::value_type;
                state = std::make_unique<v1::Detail::FactoryState<Key, decltype(keyFn), decltype(createFn)>>(std::move(keyFn), std::move(createFn));
            } else {
                auto keyFn = [](FactoryRequest const &req) -> tl::optional<ServiceIdType> {
                    return req.requester;
                };
                state = std::make_unique<v1::Detail::FactoryState<ServiceIdType, decltype(keyFn), decltype(createFn)>>(std::move(keyFn), std::move(createFn));
            }

            addDependencyTracker(DependencyTrackerKey{typeName<Interface>(), typeNameHash<Interface>()}, DependencyTrackerInfo{self->getServiceId(), std::move(state)});

            _eventQueue.pushEventWithDeadline<AddTrackerEvent>(self->getServiceId(), std::min(INTERNAL_INSERT_SERVICE_DEADLINE, self->getServiceDeadline()), typeNameHash<Interface>());

            return DependencyTrackerRegistration(self->getServiceId(), typeNameHash<Interface>(), self->getServiceDeadline());
        }

        template <typename EventT, typename Impl>
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires Derived<EventT, Event> && requires(Impl impl, EventT const &evt) {
            { impl.handleEvent(evt) } -> std::same_as<AsyncGenerator<IchorBehaviour>>;
        }
#endif
        [[nodiscard]]
        /// Register an event handler
        /// \tparam EventT type of event (has to derive from Event)
        /// \tparam Impl type of class registering handler (auto-deducible)
        /// \param serviceId id of service registering handler
        /// \param impl class that is registering handler
        /// \param targetServiceId optional service id to filter registering for, if empty, receive all events of type EventT
        /// \return RAII handler, removes registration upon destruction
        EventHandlerRegistration registerEventHandler(Impl *impl, IService *self, tl::optional<ServiceIdType> targetServiceId = {}) {
            if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                if (this != v1::Detail::_local_dm) [[unlikely]] {
                    ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
                    std::terminate();
                }
            }

            _eventCallbacks[EventT::TYPE].emplace_back(std::make_unique<EventCallbackInfo>(EventCallbackInfo{
                .listeningServiceId=self->getServiceId(),
                .filterServiceId=targetServiceId,
                .callback=std::function<AsyncGenerator<IchorBehaviour>(Event const &)>{
                    [impl](Event const &evt) { return impl->handleEvent(static_cast<EventT const &>(evt)); }
                }
            }));
            return EventHandlerRegistration(CallbackKey{self->getServiceId(), EventT::TYPE}, self->getServiceDeadline());
        }

        template <typename EventT, typename Impl>
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires Derived<EventT, Event> && requires(Impl impl, EventT const &evt, bool processed) {
            { impl.preInterceptEvent(evt) } -> std::same_as<bool>;
            { impl.postInterceptEvent(evt, processed) } -> std::same_as<void>;
        }
#endif
        [[nodiscard]]
        /// Register an event interceptor. If EventT equals Event, intercept all events. Otherwise only intercept given event.
        /// \tparam EventT type of event (has to derive from Event)
        /// \tparam Impl type of class registering handler (auto-deducible)
        /// \param serviceId id of service registering handler
        /// \param impl class that is registering handler
        /// \return RAII handler, removes registration upon destruction
        EventInterceptorRegistration registerEventInterceptor(Impl *impl, IService *self) {
            if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                if (this != v1::Detail::_local_dm) [[unlikely]] {
                    ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
                    std::terminate();
                }
            }

            uint64_t targetEventId = 0;
            if constexpr (!std::is_same_v<EventT, Event>) {
                targetEventId = EventT::TYPE;
            }
            uint64_t interceptorId = _intercepterIdCounter++;
            _eventInterceptors[targetEventId].emplace_back(std::make_unique<EventInterceptInfo>(EventInterceptInfo{.interceptorId=interceptorId, .listeningServiceId=self->getServiceId(),
                .preIntercept=std::function<bool(Event const &)>{[impl](Event const &evt){ return impl->preInterceptEvent(static_cast<EventT const &>(evt)); }},
                .postIntercept=std::function<void(Event const &, bool)>{[impl](Event const &evt, bool processed){ impl->postInterceptEvent(static_cast<EventT const &>(evt), processed); }}}));
            return {self->getServiceId(), interceptorId, targetEventId, self->getServiceDeadline()};
        }

        template <typename EventT>
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
        requires Derived<EventT, Event>
#endif
        [[nodiscard]]
        /// Register an event interceptor that is not coupled to a service. If EventT equals Event, intercept all events. Otherwise only intercept given event.
        /// \tparam EventT type of event (has to derive from Event)
        /// \tparam Impl type of class registering handler (auto-deducible)
        /// \param serviceId id of service registering handler
        /// \param impl class that is registering handler
        /// \return RAII handler, removes registration upon destruction
        EventInterceptorRegistration registerGlobalEventInterceptor(std::function<bool(EventT const &)> preInterceptFn, std::function<void(EventT const &, bool)> postInterceptFn) {
            if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                if (_started.load(std::memory_order_acquire) && this != v1::Detail::_local_dm) [[unlikely]] {
                    ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
                    std::terminate();
                }
            }

            uint64_t targetEventId = 0;
            if constexpr (!std::is_same_v<EventT, Event>) {
                targetEventId = EventT::TYPE;
            }
            uint64_t interceptorId = _intercepterIdCounter++;
            _eventInterceptors[targetEventId].emplace_back(std::make_unique<EventInterceptInfo>(EventInterceptInfo{interceptorId, {},
                [fn = std::move(preInterceptFn)](const Event &evt) -> bool { return fn(static_cast<EventT const &>(evt)); },
                [fn = std::move(postInterceptFn)](const Event &evt, bool processed) -> void { fn(static_cast<EventT const &>(evt), processed); }}));
            return {ServiceIdType{0}, interceptorId, targetEventId, DEFAULT_DEADLINE};
        }

        /// Get manager id. Thread-safe.
        /// \return id
        [[nodiscard]] ICHOR_PURE_FUNC_ATTR uint64_t getId() const noexcept {
            return _id;
        }

        /// Get communication channel associated with this manager.
        /// \return Potentially nullptr
        [[nodiscard]] CommunicationChannel* getCommunicationChannel() const noexcept {
            return _communicationChannel;
        }

        /// Get framework logger
        /// \return Potentially nullptr
        [[nodiscard]] IFrameworkLogger* getLogger() const noexcept {
            if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                if (this != v1::Detail::_local_dm) [[unlikely]] {
                    ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
                    std::terminate();
                }
            }
            return _logger;
        }

        [[nodiscard]] bool isRunning() const noexcept {
            return _started.load(std::memory_order_acquire);
        };

        /// Get number of services known to this dependency mananger
        /// \return number
        [[nodiscard]] uint64_t getServiceCount() const noexcept {
            if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                if (this != v1::Detail::_local_dm) [[unlikely]] {
                    ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
                    std::terminate();
                }
            }
            return _services.size();
        }

        /// Get IService by local ID
        /// \param id service id
        /// \return optional
        [[nodiscard]] tl::optional<v1::NeverNull<const IService*>> getIService(ServiceIdType id) const noexcept;

        /// Get IService by global ID, much slower than getting by local ID
        /// \param id service uuid
        /// \return optional
        [[nodiscard]] tl::optional<v1::NeverNull<const IService*>> getIService(Uuid id) const noexcept;


        /// The labels and filter of service id, if it exists. Valid until it is removed.
        [[nodiscard]] tl::optional<v1::NeverNull<ServiceMeta const*>> getServiceMeta(ServiceIdType id) const noexcept;

        template <typename Interface>
        [[nodiscard]] tl::optional<std::pair<Interface*, IService*>> getService(ServiceIdType id) const noexcept {
            if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                if (this != v1::Detail::_local_dm) [[unlikely]] {
                    ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
                    std::terminate();
                }
            }

            auto svc = _services.find(id);

            if(svc == _services.end()) {
                return {};
            }

            auto intf = std::find_if(svc->second->getInterfaces().begin(), svc->second->getInterfaces().end(), [](Dependency const &d) {
                return d.interfaceNameHash == typeNameHash<Interface>();
            });

            if(intf == svc->second->getInterfaces().end()) {
                return {};
            }
            Interface* ret{};
            IService* retIsvc{};
            auto inject = [&ret, &retIsvc](v1::NeverNull<void*> svc2, IService& isvc){ ret = reinterpret_cast<Interface*>(svc2.get()); retIsvc = &isvc; };
            InjectFunction const f{inject};
            svc->second->insertSelfInto(typeNameHash<Interface>(), ServiceIdType{0}, f);
            svc->second->getDependees().erase(ServiceIdType{0});

            return std::pair<Interface*, IService*>(ret, retIsvc);
        }

        template <typename Interface>
        [[nodiscard]] std::vector<v1::NeverNull<Interface*>> getStartedServices() noexcept {
            if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                if (this != v1::Detail::_local_dm) [[unlikely]] {
                    ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
                    std::terminate();
                }
            }
            std::vector<v1::NeverNull<Interface*>> ret{};
            auto inject = [&ret](v1::NeverNull<void*> svc2, IService& /*isvc*/){ ret.push_back(reinterpret_cast<Interface*>(svc2.get())); };
            InjectFunction const f{inject};
            for(auto &[key, svc] : _services) {
                if(svc->getServiceState() != ServiceState::ACTIVE) {
                    continue;
                }
                svc->insertSelfInto(typeNameHash<Interface>(), ServiceIdType{0}, f);
                svc->getDependees().erase(ServiceIdType{0});
            }

            return ret;
        }

        /// Get all services by given template interface type, regardless of state
        /// Do not use in coroutines or other threads.
        /// Not thread-safe.
        /// \tparam Interface interface to search for
        /// \return list of found services
        template <typename Interface>
        [[nodiscard]] std::vector<std::pair<Interface&, IService&>> getAllServicesOfType() noexcept {
            if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                if (this != v1::Detail::_local_dm) [[unlikely]] {
                    ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
                    std::terminate();
                }
            }
            std::vector<std::pair<Interface&, IService&>> ret{};
            auto inject = [&ret](v1::NeverNull<void*> svc2, IService & isvc){ ret.emplace_back(*reinterpret_cast<Interface*>(svc2.get()), isvc); };
            InjectFunction const f{inject};
            for(auto &[key, svc] : _services) {
                auto intf = std::find_if(svc->getInterfaces().begin(), svc->getInterfaces().end(), [](const Dependency &dep) {
                    return dep.interfaceNameHash == typeNameHash<Interface>();
                });
                if(intf == svc->getInterfaces().end()) {
                    continue;
                }
                svc->insertSelfInto(typeNameHash<Interface>(), ServiceIdType{0}, f);
                svc->getDependees().erase(ServiceIdType{0});
            }

            return ret;
        }

        [[nodiscard]] std::vector<Dependency> getDependencyRequestsForService(ServiceIdType svcId) const noexcept;
        [[nodiscard]] DependentServicesView getDependentsForService(ServiceIdType svcId) const noexcept;
        [[nodiscard]] std::span<Dependency const> getProvidedInterfacesForService(ServiceIdType svcId) const noexcept;
        [[nodiscard]] TrackersView getTrackersForService(ServiceIdType svcId) const noexcept;
        /// A required dependency of a service that isn't running, that no provider fills
        struct MissingDependency final {
            ServiceIdType service;
            std::string_view implementationName;
            std::string_view interfaceName;
            /// Whether a factory of the interface is registered (registerFactory()), which may be declining the request
            bool hasFactory;
        };
        /// What keeps services from starting: the required dependencies of the services that aren't started (INSTALLED) that nothing fills.
        /// In the order of the service ids. Diagnostics, it looks at all services.
        [[nodiscard]] std::vector<MissingDependency> getMissingDependencies() const noexcept;
        /// The services that the factories of svcId (see registerFactory()) created and that are not going away, in the order they were created
        [[nodiscard]] std::vector<ServiceIdType> getServicesCreatedBy(ServiceIdType svcId) const noexcept;

        /// For how many services the manager keeps coroutine counts: those with unfinished coroutines, plus those that ever had one and haven't been
        /// removed. Diagnostics, it shows whether the counts of removed services are cleaned up.
        [[nodiscard]] uint64_t getCoroutineCountsSize() const noexcept;

#ifdef ICHOR_HAVE_STD_STACKTRACE
        /// The events and services of coroutines that haven't finished yet, with the stack trace of where each last suspended.
        /// The stack traces are empty unless setCoroutineStackTracesEnabled(true) was called before the coroutine suspended.
        [[nodiscard]] std::vector<std::tuple<Ichor::Event const &, ServiceIdType, std::stacktrace const &>> getServiceIdsWhichHaveActiveCoroutines() const noexcept;
#endif

        /// Record a stack trace every time a coroutine of this manager suspends, see getServiceIdsWhichHaveActiveCoroutines().
        /// Off by default, as capturing a stack trace on every suspension is expensive (in the order of a microsecond).
        /// Only has an effect when Ichor was compiled with std::stacktrace support (ICHOR_HAVE_STD_STACKTRACE).
        /// Call before starting the manager's queue, or from the manager's thread.
        void setCoroutineStackTracesEnabled(bool enabled) noexcept;
        [[nodiscard]] bool coroutineStackTracesEnabled() const noexcept {
            return _coroutineStackTracesEnabled;
        }

        /// Returns a non-allocating view of currently known services and their status.
        /// Do not use in coroutines or other threads. Not thread-safe.
        /// \return view of [serviceId, service]
        [[nodiscard]] ServicesView getAllServices() const noexcept;

        /// Blocks until the queue is empty or the specified timeout has passed.
        /// Mainly useful for tests
        void runForOrQueueEmpty(std::chrono::milliseconds ms = 100ms) const noexcept;

        /// Convenience function. Gets the class name of the implementation for given serviceId.
        /// \param serviceId
        /// \return nullopt if serviceId does not exist, name of implementation class otherwise
        [[nodiscard]] tl::optional<std::string_view> getImplementationNameFor(ServiceIdType serviceId) const noexcept;

        /// Gets the associated event queue
        [[nodiscard]] ICHOR_PURE_FUNC_ATTR IEventQueue& getEventQueue() const noexcept;

        /// Waits until a service has started (is ACTIVE), returns immediately if it already has. Also for a service that was just created.
        /// \return an error if that won't happen: its start() failed, it is removed, or everything is quitting
        [[nodiscard]] Task<tl::expected<void, WaitError>> waitForServiceStarted(ServiceIdType svcId);
        [[nodiscard]] Task<tl::expected<void, WaitError>> waitForServiceStarted(v1::NeverNull<IService*> svc);

        /// Waits until a service has stopped, returns immediately if it already has (or if it hasn't started yet). It may be removed right after.
        /// A service can't wait for itself like this: its stop() waits for its coroutines.
        /// \return an error if everything is quitting
        [[nodiscard]] Task<tl::expected<void, WaitError>> waitForServiceStopped(ServiceIdType svcId);
        [[nodiscard]] Task<tl::expected<void, WaitError>> waitForServiceStopped(v1::NeverNull<IService*> svc);

    private:
        /// extra: further constructor arguments of Impl, its Config if it has one
        template<typename Impl, typename ReturnImpl, typename... Interfaces, typename... Extra>
        v1::ServiceProtectedPointer<ReturnImpl> internalCreateServiceManager(Properties&& properties, ServiceMeta&& meta, RelativeDeadline deadline = DEFAULT_DEADLINE, Extra&&... extra) {
            if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                if (_started.load(std::memory_order_acquire) && this != v1::Detail::_local_dm) [[unlikely]] {
                    ICHOR_EMERGENCY_LOG1(_logger, "Function called from wrong thread.");
                    std::terminate();
                }
            }
            if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                // Until ServiceMeta, it was a property. Without this check, the service would be offered to all services.
                if (auto const filter = properties.find("Filter"); filter != properties.end() && filter->second.type_hash() == typeNameHash<Filter>()) [[unlikely]] {
                    ICHOR_EMERGENCY_LOG1(_logger, "Ichor doesn't read a Filter from the properties of a service, give the service a ServiceMeta with that filter instead");
                    std::terminate();
                }
            }
            if constexpr(RequestsDependenciesWith<Impl, Extra...> || DeclaresDependencies<Impl>) {
                static_assert(DeclaresDependencies<Impl> || !std::is_default_constructible_v<Impl>, "Cannot have a dependencies constructor and a default constructor simultaneously.");
                static_assert(DeclaresDependencies<Impl> || !RequestsProperties<Impl>, "Cannot have a dependencies constructor and a properties constructor simultaneously.");
                auto cmpMgr = v1::Detail::DependencyLifecycleManager<Impl>::template create<>(std::forward<Properties>(properties), InterfacesList<Interfaces...>, std::forward<Extra>(extra)...);
                cmpMgr->_meta = std::move(meta);
                auto serviceId = cmpMgr->serviceId();

                if constexpr (sizeof...(Interfaces) > 0) {
                    static_assert(!ListContainsInterface<IFrameworkLogger, Interfaces...>::value, "IFrameworkLogger cannot have any dependencies");
                }

                logAddService<Impl, Interfaces...>(serviceId);

                auto event_deadline = std::min(INTERNAL_DEPENDENCY_DEADLINE, deadline);

                cmpMgr->getService().setServiceDeadline(deadline);

                if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                    if (_services.contains(serviceId)) [[unlikely]] {
                        ICHOR_EMERGENCY_LOG1(_logger, "Service id already exists. Bug in Ichor?");
                        std::terminate();
                    }
                }

                Impl* impl = &cmpMgr->getService();
                DependencyRegister const *reg = cmpMgr->getDependencyRegistry();
                // Can't directly emplace mgr into _services as that would result into modifying the container while iterating.
                _eventQueue.pushEventWithDeadline<InsertServiceEvent>(serviceId, std::min(INTERNAL_INSERT_SERVICE_DEADLINE, deadline), std::move(cmpMgr));

                for (auto const &[key, registration] : reg->_registrations) {
                    auto const &props = std::get<tl::optional<Properties>>(registration);
                    _eventQueue.pushEventWithDeadline<DependencyRequestEvent>(serviceId, event_deadline, std::get<Dependency>(registration), props.has_value() ? &props.value() : tl::optional<Properties const *>{});
                }

                if constexpr(IsConstructorInjector<Impl>) {
                    return v1::ServiceProtectedPointer{static_cast<IService*>(impl)};
                } else {
                    return v1::ServiceProtectedPointer{impl};
                }
            } else {
                static_assert(!(std::is_default_constructible_v<Impl> && RequestsProperties<Impl>), "Cannot have a properties constructor and a default constructor simultaneously.");
                auto cmpMgr = v1::Detail::LifecycleManager<Impl, Interfaces...>::template create<>(std::forward<Properties>(properties), InterfacesList<Interfaces...>, std::forward<Extra>(extra)...);
                cmpMgr->_meta = std::move(meta);
                auto serviceId = cmpMgr->serviceId();

                if constexpr (sizeof...(Interfaces) > 0) {
                    if constexpr (ListContainsInterface<IFrameworkLogger, Interfaces...>::value) {
                        static_assert(!IsConstructorInjector<Impl>, "Framework loggers cannot use constructor injection");
                        _logger = cmpMgr->getService().getImplementation();
                    }
                }

                cmpMgr->getService().setServiceDeadline(deadline);

                logAddService<Impl, Interfaces...>(serviceId);

                if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                    if (_services.contains(serviceId)) [[unlikely]] {
                        ICHOR_EMERGENCY_LOG1(_logger, "Service id already exists. Bug in ichor?");
                        std::terminate();
                    }
                }

                Impl* impl = &cmpMgr->getService();
                _eventQueue.pushEventWithDeadline<InsertServiceEvent>(serviceId, std::min(INTERNAL_INSERT_SERVICE_DEADLINE, deadline), std::move(cmpMgr));

                if constexpr(IsConstructorInjector<Impl>) {
                    return v1::ServiceProtectedPointer{static_cast<IService*>(impl)};
                } else {
                    return v1::ServiceProtectedPointer{impl};
                }
            }
        }

        /// The service lives longer than the pointer to it, which the lifetime annotations of ServiceProtectedPointer don't know
        template <typename T>
        [[nodiscard]] static T *serviceOf(v1::ServiceProtectedPointer<T> const &svc) noexcept {
            return svc.get();
        }

        /// Convenience function to log adding of services
        /// \tparam Impl
        /// \tparam Interface1
        /// \tparam Interface2
        /// \tparam Interfaces
        /// \param id
        template <typename Impl, typename Interface1, typename Interface2, typename... Interfaces>
        void logAddService(ServiceIdType id) {
            if(_logger != nullptr && _logger->getLogLevel() <= LogLevel::LOG_DEBUG) {
                std::string out;
                fmt::format_to(std::back_inserter(out), "added ServiceManager<{}, {}, ", typeName<Interface1>(), typeName<Interface2>());
                (fmt::format_to(std::back_inserter(out), "{}, ", typeName<Interfaces>()), ...);
                fmt::format_to(std::back_inserter(out), "{}>", typeName<Impl>());
                ICHOR_LOG_DEBUG(_logger, "{} {}", out.data(), id);
            }
        }

        /// Convenience function to log adding of services
        /// \tparam Impl
        /// \tparam Interface
        /// \param id
        template <typename Impl, typename Interface>
        void logAddService(ServiceIdType id) {
            if(_logger != nullptr && _logger->getLogLevel() <= LogLevel::LOG_DEBUG) {
                ICHOR_LOG_DEBUG(_logger, "added ServiceManager<{}, {}> {}", typeName<Interface>(), typeName<Impl>(), id);
            }
        }

        /// Convenience function to log adding of services
        /// \tparam Impl
        /// \param id
        template <typename Impl>
        void logAddService(ServiceIdType id) {
            if(_logger != nullptr && _logger->getLogLevel() <= LogLevel::LOG_DEBUG) {
                ICHOR_LOG_DEBUG(_logger, "added ServiceManager<{}> {}", typeName<Impl>(), id);
            }
        }

        void handleEventCompletion(Event const &evt);
        ///
        /// \param evt
        /// \return number of event handlers broadcasted to and a pointer to a potentially moved evt due to coroutines.
        [[nodiscard]] std::pair<uint64_t, Event*> broadcastEvent(std::unique_ptr<Event> &evt);
        /// Sets the communication channel. Only to be used from inside the CommunicationChannel class itself.
        /// \param channel
        void setCommunicationChannel(v1::NeverNull<CommunicationChannel*> channel);
        /// Unlinks this DM from the communication channel. Only to be used from inside the CommunicationChannel class itself.
        void clearCommunicationChannel();
        /// Called from the queue implementation
        void start();
        /// Called from the queue implementation
        void processEvent(std::unique_ptr<Event> &evt);

        /// State of processEvent() that the handlers of internal events need access to
        struct ProcessEventContext final {
            /// Null after a handler moved the event into _scopedGenerators, to keep it alive for a coroutine
            std::unique_ptr<Event> &uniqueEvt;
            /// The event being processed. A handler that moves uniqueEvt has to repoint this to wherever the event lives now, the post interceptors use it.
            Event *evt;
        };
        // processEvent() dispatches every internal event type to one of these, each is implemented in its own file in src/ichor/event_handlers
        void handleEvent(ReconcileEvent &evt, ProcessEventContext &ctx);
        void handleEvent(DependencyRequestEvent &evt, ProcessEventContext &ctx);
        void handleEvent(QuitEvent &evt, ProcessEventContext &ctx);
        void handleEvent(InsertServiceEvent &evt, ProcessEventContext &ctx);
        void handleEvent(StopServiceEvent &evt, ProcessEventContext &ctx);
        void handleEvent(StartServiceEvent &evt, ProcessEventContext &ctx);
        void handleEvent(RemoveServiceEvent &evt, ProcessEventContext &ctx);
        void handleEvent(UpdatePropertiesEvent &evt, ProcessEventContext &ctx);
        void handleEvent(UpdateConfigEvent &evt, ProcessEventContext &ctx);
        void handleEvent(RemoveEventHandlerEvent &evt, ProcessEventContext &ctx);
        void handleEvent(RemoveEventInterceptorEvent &evt, ProcessEventContext &ctx);
        void handleEvent(AddTrackerEvent &evt, ProcessEventContext &ctx);
        void handleEvent(RemoveTrackerEvent &evt, ProcessEventContext &ctx);
        void handleEvent(ContinuableEvent &evt, ProcessEventContext &ctx);
        void handleEvent(ContinuableStartEvent &evt, ProcessEventContext &ctx);
        void handleEvent(RunFunctionEvent &evt, ProcessEventContext &ctx);
        void handleEvent(RunFunctionEventAsync &evt, ProcessEventContext &ctx);

        // Reconciling, see Lifecycle.h and src/ichor/dependency_management/Reconciler.cpp

        /// Something changed for svc: reconcile it in a ReconcileEvent with this deadline, by default its own (if earlier than
        /// INTERNAL_DEPENDENCY_DEADLINE). Doesn't do anything else, so this can be called from anywhere.
        void markDirty(ILifecycleManager &svc);
        void markDirty(ILifecycleManager &svc, RelativeDeadline deadline);
        /// Reconciles the services marked with this deadline, or the first of them
        void reconcileDirtyServices(RelativeDeadline deadline);
        /// Takes the steps svc can take now towards what it should be. Can remove svc. deadline: of the event being handled.
        void reconcile(ILifecycleManager &svc, RelativeDeadline deadline);
        /// Gives back the providers of svc that want to stop, as far as svc can do without them in its state
        void releaseLeavingProviders(ILifecycleManager &svc, RelativeDeadline deadline);
        /// Injects the active services svc can be interested in and that it doesn't have yet. onlyMissing: see activeProvidersFor()
        void injectActiveProviders(ILifecycleManager &svc, bool onlyMissing);
        /// Injects provider into svc if its filter accepts svc and svc takes it. Returns whether a dependency without a provider got one.
        bool injectProvider(ILifecycleManager &provider, ILifecycleManager &svc);
        /// Run the start() or stop() of svc. Return false if it suspended: its ContinuableStartEvent calls finishTransition() then.
        [[nodiscard]] bool startService(ILifecycleManager &svc);
        [[nodiscard]] bool stopService(ILifecycleManager &svc);
        void finishTransition(ServiceIdType svcId);
        void finishStartingService(ILifecycleManager &svc);
        void finishStoppingService(ILifecycleManager &svc);
        /// INJECTING -> ACTIVE, and injects svc into the services requesting it
        void activateService(ILifecycleManager &svc);
        /// ACTIVE -> UNINJECTING, and asks the services using svc to give it back
        void uninjectService(ILifecycleManager &svc, RelativeDeadline deadline);
        /// Removes svc, which has to be INSTALLED and not used by others
        void removeService(ILifecycleManager &svc, RelativeDeadline deadline);
        /// Before removing svc: it is no longer a dependee of the services injected into it. Only for a service that is going to be removed, a
        /// stopped service keeps its injected dependencies.
        void forgetDependenciesOfRemovedService(ILifecycleManager &svc, RelativeDeadline deadline);
        /// Every service should be removed from now on
        void quitServices();
        /// Asks the services with the earliest deadline that haven't been asked yet to stop, once all those with an earlier one have stopped.
        /// Doesn't wait for the latter if stalled.
        void quitNextServices(bool stalled);
        /// Called regularly by the queue, also when there are no events. A stop() can wait for something that only a service with a later deadline
        /// does when it stops, which would otherwise never be asked to.
        void continueQuit() {
            if(!_quitGroups.empty()) [[unlikely]] {
                continueStalledQuit();
            }
        }
        void continueStalledQuit();
        /// svc doesn't count as started anymore: its start() failed or its stop() is done
        void countStopped(ILifecycleManager const &svc);
        /// See waitForServiceStarted() and waitForServiceStopped()
        [[nodiscard]] Task<tl::expected<void, WaitError>> waitForState(ServiceIdType svcId, bool started);
        /// Resumes the coroutines waiting for svcId to start (or stop), with an error if that isn't going to happen
        void finishStateWaiters(ServiceIdType svcId, bool started, tl::optional<WaitError> error);

        /// Called from the queue implementation
        void stop();
        /// Called from the queue implementation
        void addInternalServiceManager(std::unique_ptr<ILifecycleManager> svc);
        void clearServiceRegistrations(ServiceIdType svcId);
        void removeInternalService(ServiceIdType svcId);
        /// Calls fn with the interceptors of eventType (0 for those of all events) that were registered before interceptor id registeredBefore,
        /// in the order they were registered
        template <typename Fn>
        void forEachInterceptor(uint64_t eventType, uint64_t registeredBefore, Fn &&fn);
        /// Handles an internal event, see src/ichor/event_handlers. Returns false for other events.
        bool handleInternalEvent(uint64_t evtType, ProcessEventContext &ctx);
        /// Check if there is a coroutine for the given serviceId that is still waiting on something
        /// \param serviceId
        /// \return
        [[nodiscard]] bool existingCoroutineFor(ServiceIdType serviceId) const noexcept;
        void checkIfCanQuit() noexcept;

        struct [[nodiscard]] ScopedGenerator final {
            std::unique_ptr<IGenerator> generator;
            v1::ReferenceCountedPointer<Event> event;

            ScopedGenerator(std::unique_ptr<IGenerator> _generator, v1::ReferenceCountedPointer<Event> _event) : generator(std::move(_generator)), event(std::move(_event)) {}
        };

        /// Parks a suspended coroutine in _scopedGenerators until its ContinuableEvent or ContinuableStartEvent, and counts it for the service
        /// its generator belongs to (which has to be set already). Returns where it's parked, until the next change to _scopedGenerators.
        ScopedGenerator &addScopedGenerator(uint64_t promiseId, ScopedGenerator &&scopedGenerator);
        /// Removes the finished coroutine promiseId of svcId. Returns whether it was svcId's last one.
        bool removeScopedGenerator(uint64_t promiseId, ServiceIdType svcId);
        /// The event to await for a coalesced push of eventType by svcId: a new one on the event that an earlier push of that type by svcId
        /// waits on, or nullptr if there is no such push.
        [[nodiscard]] AsyncManualResetEvent *coalescedEventWaiter(ServiceIdType svcId, uint64_t eventType);
        /// Registers that a coroutine awaits the completion of event eventId of type eventType, pushed by svcId. Returns the event to await.
        [[nodiscard]] AsyncManualResetEvent &addEventWaiter(uint64_t eventId, ServiceIdType svcId, uint64_t eventType);

        using ServiceEntry = std::pair<ServiceIdType, std::unique_ptr<ILifecycleManager>>; // _services' value_type
        /// Adds a service in _services to the indexes of which services can be interested in each other, see _providersByInterface
        void indexService(ILifecycleManager const &mgr);
        void unindexService(ILifecycleManager const &mgr);
        /// Clears _services and their indexes
        void clearServices() noexcept;
        /// The active services that can be injected into mgr: they offer an interface it requests, in the order of their
        /// ranks and then of _services. onlyMissing: only for the
        /// dependencies that take one provider and have none, instead of for all of them.
        [[nodiscard]] std::vector<ServiceEntry*> activeProvidersFor(ILifecycleManager const &mgr, bool onlyMissing);
        /// Whether dep takes one provider and has none. With ALLOW_MULTIPLE a dependency already has all active providers.
        [[nodiscard]] static bool missesItsProvider(Dependency const &dep) noexcept {
            return dep.satisfied == 0 && (dep.flags & DependencyFlags::ALLOW_MULTIPLE) != DependencyFlags::ALLOW_MULTIPLE;
        }
        /// The services mgr can be injected into: they request one of its interfaces, in the order of _services
        [[nodiscard]] std::vector<ServiceEntry*> possibleDependentsOf(ILifecycleManager const &mgr);
        /// The services that request interfaceHash, in the order of _services
        [[nodiscard]] std::vector<ServiceEntry*> servicesRequesting(uint64_t interfaceHash);
        struct Binding;
        /// Binds svcId, created but not inserted yet, to requester (see Binding). factory/owner: the factory registration and its service that
        /// created it, if any.
        void bindNewService(ServiceIdType svcId, ServiceIdType requester, v1::Detail::IFactoryState *factory, ServiceIdType owner);
        /// Offers bound service svcId to requester as well
        void bindToAnotherRequester(ServiceIdType svcId, ServiceIdType requester);
        /// requester is being removed: the bound services offered to it aren't anymore. Stops and removes those of them without requesters left.
        void unbindRemovedRequester(ServiceIdType requester);
        /// Stops and removes bound service svcId once, unless quitting (which stops and removes everything anyway)
        void removeBoundService(Binding &binding, ServiceIdType svcId);
        /// The factory tracker gets requester's request for its interface, see registerFactory()
        void handleFactoryRequest(DependencyTrackerInfo const &tracker, ServiceIdType requester, RelativeDeadline deadline, Dependency const &dependency, tl::optional<v1::NeverNull<Properties const *>> properties);
        void addDependencyTracker(DependencyTrackerKey key, DependencyTrackerInfo &&info);
        /// Erases the trackers of svcId, those of interfaceHash only if given. The services its factories created are stopped and removed.
        void eraseDependencyTrackers(ServiceIdType svcId, tl::optional<uint64_t> interfaceHash);
        /// Indexes the providers of interfaceHash by that label as well, see _selectedLabelsByInterface
        void addSelectedLabel(uint64_t interfaceHash, Select::Label const &label);
        /// Calls fn(key) for the keys of _providersBySelectedLabel and _selectingDependents that provider mgr is under
        template <typename Fn>
        void forEachSelectedLabelKey(ILifecycleManager const &mgr, Fn &&fn) const;
        /// Adds the entry of svcId in _services, if it is there
        void addServiceTo(ServiceIdType svcId, std::vector<ServiceEntry*> &entries);
        /// Puts entries in the order of _services, without duplicates
        static void inServicesOrder(std::vector<ServiceEntry*> &entries) noexcept;

        unordered_map<ServiceIdType, std::unique_ptr<ILifecycleManager>, ServiceIdHash> _services{}; // key = service id
        static_assert(std::contiguous_iterator<decltype(_services)::iterator>, "the order of _services is the order of the addresses of its entries, which decides the order dependencies are offered in, see inServicesOrder()");
        // Which services can be interested in each other, so that inserting a service or one coming online doesn't look through all services.
        // A bound service (see Binding) is only in _providersForService, under each service it is offered to. Dependencies and the
        // ServiceMeta are read when a service is inserted, they can't change afterwards.
        unordered_map<uint64_t, unordered_set<ServiceIdType, ServiceIdHash>> _providersByInterface{}; // key = interface name hash
        unordered_map<ServiceIdType, std::vector<ServiceIdType>, ServiceIdHash> _providersForService{}; // key = a service bound services are offered to, value = those, usually one
        /// A service that is only offered to some services: created by a factory or with createServiceManagerFor() for them, or with a Filter
        /// that only matches one (Filter::onlyMatchingServiceId()). Made before the service is inserted, if it is created for someone.
        struct Binding final {
            std::vector<ServiceIdType> requesters; // the services it is offered to, in the order they got it
            v1::Detail::IFactoryState *factory{}; // the factory registration that created it, until that registration goes away
            ServiceIdType owner{0}; // the service of that factory, 0 if no factory created it
            bool removeWithRequesters{}; // stop and remove it once its last requester is removed (not for a Filter)
            bool removing{}; // it is being stopped and removed
        };
        unordered_map<ServiceIdType, Binding, ServiceIdHash> _bindings{}; // key = bound service
        unordered_map<uint64_t, unordered_set<ServiceIdType, ServiceIdHash>> _dependentsByInterface{}; // key = interface name hash of a dependency requested without a Select
        // Requests with a Select are indexed by what they select: one provider id, or the value of one label (their first Select::where()).
        // Providers are indexed by the values of the labels that requests of their interfaces select on.
        struct SelectedLabel final {
            std::string key;
            uint64_t typeHash;
            uint64_t (*hash)(Ichor::v1::any const &) noexcept;
        };
        unordered_map<uint64_t, std::vector<SelectedLabel>> _selectedLabelsByInterface{}; // key = interface name hash. Only grows.
        unordered_map<uint64_t, unordered_set<ServiceIdType, ServiceIdHash>> _providersBySelectedLabel{}; // key = selectedLabelKey(), unbound providers only
        unordered_map<uint64_t, unordered_set<ServiceIdType, ServiceIdHash>> _selectingDependents{}; // key = selectedLabelKey() or selectedIdKey()
        unordered_map<uint64_t, unordered_set<ServiceIdType, ServiceIdHash>> _selectingDependentsByInterface{}; // key = interface name hash, for servicesRequesting()
        unordered_map<DependencyTrackerKey, std::vector<DependencyTrackerInfo>, DependencyTrackerKeyHash, std::equal_to<>> _dependencyRequestTrackers{}; // key = interface name hash
        // Each behind its own allocation, so that registering one while another runs doesn't move the running one. They are only removed by events,
        // and when their service stops, never while they are being called.
        unordered_map<uint64_t, std::vector<std::unique_ptr<EventCallbackInfo>>> _eventCallbacks{}; // key = event id
        unordered_map<uint64_t, std::vector<std::unique_ptr<EventInterceptInfo>>> _eventInterceptors{}; // key = event id, 0 for all events. In the order of their ids.
        unordered_map<uint64_t, ScopedGenerator> _scopedGenerators{}; // key = promise id
        /// How many of the coroutines in _scopedGenerators concern a service. Entries stay at zero until the service is removed, so that parking and
        /// finishing coroutines doesn't insert and erase entries every time.
        struct CoroutineCounts final {
            uint64_t owned{}; // coroutines of the service itself, for existingCoroutineFor()
            uint64_t about{}; // coroutines whose event is about the service, only counted with hardening or internal debugging, for removeInternalService()
        };
        unordered_map<ServiceIdType, CoroutineCounts, ServiceIdHash> _coroutineCounts{}; // key = service id
        // unordered_map<uint64_t, v1::ReferenceCountedPointer<Event>> _scopedEvents{}; // key = promise id
        unordered_map<uint64_t, EventWaiter> _eventWaiters{}; // key = event id
        /// The events in _eventWaiters that a service pushed of one type, for coalesced pushes: one of their ids and how many there are
        struct EventWaitersOfService final {
            uint64_t eventId;
            uint64_t count;
        };
        unordered_map<EventWaiterKey, EventWaitersOfService, EventWaiterKeyHash> _eventWaitersByService{};
        /// Lives in the coroutine that waits, see waitForState()
        struct StateWaiter final {
            bool forStart; // or for stopping
            AsyncManualResetEvent evt{};
            tl::optional<WaitError> error{};
        };
        unordered_map<ServiceIdType, std::vector<StateWaiter*>, ServiceIdHash> _stateWaiters{}; // key = service id
        /// Services to reconcile with one deadline
        struct DirtyServices final {
            RelativeDeadline deadline{};
            std::vector<ServiceIdType> ids{};
            size_t next{}; // index in ids of the first one not handled yet
            bool eventQueued{}; // whether there is a ReconcileEvent for it, false if it is empty
        };
        bool _hasRanks{}; // whether any service has had a rank, see ServiceMeta::rank()
        std::vector<DirtyServices> _dirtyServices{};
        /// Services that stop at the same time when quitting
        struct QuitGroup final {
            std::vector<ServiceIdType> ids{};
            uint64_t notStopped{};
            bool asked{};
        };
        std::map<RelativeDeadline, QuitGroup> _quitGroups{}; // those that haven't stopped yet
        /// How long nothing has to have stopped before services with a later deadline are asked to stop as well
        static constexpr std::chrono::seconds QUIT_STALL_TIMEOUT{1};
        std::chrono::steady_clock::time_point _lastQuitProgress{};
        uint64_t _servicesNotInstalled{}; // starting, running or stopping, without the internal ones
        IEventQueue &_eventQueue;
        IFrameworkLogger *_logger{};
        std::atomic<bool> _started{false};
        CommunicationChannel *_communicationChannel{};
        uint64_t _id{_managerIdCounter.fetch_add(1, std::memory_order_relaxed)};
        uint64_t _intercepterIdCounter{1};
        bool _quitEventReceived{};
        bool _quitDone{};
        bool _coroutineStackTracesEnabled{};
        constinit static std::atomic<uint64_t> _managerIdCounter;

        friend class IEventQueue;
        friend class BaseEventQueue;
        friend class ILifecycleManager;
        friend class CommunicationChannel;
    };


    namespace v1::Detail {
        // Used internally to insert events where passing around the DM isn't feasible
        // Only use if you know for sure you're on the correct thread.
        constinit thread_local extern DependencyManager *_local_dm;
    }

    /// Returns thread-local manager. Can only be used after the manager's start() function has been called.
    /// \return
    [[nodiscard]] DependencyManager& GetThreadLocalManager() noexcept;
    [[nodiscard]] bool HasThreadLocalManager() noexcept;
}

#include <ichor/coroutines/AsyncGeneratorDetail.h>
