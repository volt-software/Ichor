#pragma once

#include <ichor/Common.h>
#include <ichor/CoreTypes.h>
#include <ichor/dependency_management/Dependency.h>
#include <ichor/stl/NeverAlwaysNull.h>
#include <tl/optional.h>
#include <functional>
#include <type_traits>
#include <utility>

namespace Ichor {
    /// What a factory registered with DependencyManager::registerFactory() gets when a service requests its interface
    struct FactoryRequest final {
        /// The service requesting the interface
        ServiceIdType requester;
        /// Its priority, for the service the factory creates for it
        uint64_t priority;
        /// The dependency it registered
        Dependency const &dependency;
        /// The properties it registered the dependency with, if any
        tl::optional<v1::NeverNull<Properties const *>> properties;
    };
}

namespace Ichor::v1::Detail {
    /// The bookkeeping of a factory: which service it created for which key. The DependencyManager binds those services to their requesters.
    class IFactoryState {
    public:
        IFactoryState() noexcept = default;
        IFactoryState(const IFactoryState&) = delete;
        IFactoryState(IFactoryState&&) = delete;
        IFactoryState& operator=(const IFactoryState&) = delete;
        IFactoryState& operator=(IFactoryState&&) = delete;
        virtual ~IFactoryState() noexcept = default;

        struct Child final {
            ServiceIdType id;
            bool created; // false: an existing one, for an earlier request with the same key
        };

        /// The service for req: the one created earlier for its key, or a new one from the factory. None if the factory declines.
        [[nodiscard]] virtual tl::optional<Child> childFor(FactoryRequest const &req) = 0;
        /// child is going away, a next request for its key gets a new one
        virtual void forget(ServiceIdType child) noexcept = 0;
        /// The service created for req removed itself, see DependencyManager::registerFactory()
        virtual void lost(FactoryRequest const &req) = 0;
    };

    /// keyFn: FactoryRequest -> tl::optional<Key>, none declines. createFn: FactoryRequest -> tl::optional<ServiceIdType>, the new service.
    /// lostFn: called with a FactoryRequest, can be empty
    template <typename Key, typename KeyFn, typename CreateFn>
    class FactoryState final : public IFactoryState {
        using KeyHash = std::conditional_t<std::is_same_v<Key, ServiceIdType>, ServiceIdHash, ankerl::unordered_dense::hash<Key>>;
    public:
        FactoryState(KeyFn keyFn, CreateFn createFn, std::function<void(FactoryRequest const &)> lostFn) noexcept : _keyFn(std::move(keyFn)), _createFn(std::move(createFn)), _lostFn(std::move(lostFn)) {}
        FactoryState(const FactoryState&) = delete;
        FactoryState(FactoryState&&) = delete;
        FactoryState& operator=(const FactoryState&) = delete;
        FactoryState& operator=(FactoryState&&) = delete;
        ~FactoryState() noexcept final = default;

        [[nodiscard]] tl::optional<Child> childFor(FactoryRequest const &req) final {
            tl::optional<Key> key = _keyFn(req);

            if(!key) {
                return {};
            }

            if(auto const existing = _children.find(*key); existing != _children.end()) {
                return Child{.id = existing->second, .created = false};
            }

            tl::optional<ServiceIdType> created = _createFn(req);

            if(!created) {
                return {};
            }

            _keys.emplace(*created, *key);
            _children.emplace(std::move(*key), *created);
            return Child{.id = *created, .created = true};
        }

        void forget(ServiceIdType child) noexcept final {
            if(auto const keyIt = _keys.find(child); keyIt != _keys.end()) {
                _children.erase(keyIt->second);
                _keys.erase(keyIt);
            }
        }

        void lost(FactoryRequest const &req) final {
            if(_lostFn) {
                _lostFn(req);
            }
        }

    private:
        KeyFn _keyFn;
        CreateFn _createFn;
        std::function<void(FactoryRequest const &)> _lostFn;
        unordered_map<Key, ServiceIdType, KeyHash> _children{};
        unordered_map<ServiceIdType, Key, ServiceIdHash> _keys{};
    };
}
