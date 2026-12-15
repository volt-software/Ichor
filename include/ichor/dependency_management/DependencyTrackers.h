#pragma once

#include <functional>
#include <string_view>
#include <ichor/ConstevalHash.h>
#include <ichor/CoreTypes.h>
#include <ichor/Enums.h>
#include <ichor/events/Event.h>
#include <ichor/coroutines/AsyncGenerator.h>
#include <ichor/dependency_management/Factory.h>
#include <memory>

namespace Ichor {
    struct DependencyTrackerInfo final {
        explicit DependencyTrackerInfo(ServiceIdType _svcId, std::function<AsyncGenerator<IchorBehaviour>(Event const &)> _trackFunc, std::function<AsyncGenerator<IchorBehaviour>(Event const &)> _untrackFunc) noexcept : svcId(_svcId), trackFunc(std::move(_trackFunc)), untrackFunc(std::move(_untrackFunc)) {}
        /// A factory, see DependencyManager::registerFactory(): the manager handles its requests itself
        explicit DependencyTrackerInfo(ServiceIdType _svcId, std::unique_ptr<v1::Detail::IFactoryState> _factory) noexcept : svcId(_svcId), factory(std::move(_factory)) {}
        ServiceIdType svcId;
        std::function<AsyncGenerator<IchorBehaviour>(Event const &)> trackFunc;
        std::function<AsyncGenerator<IchorBehaviour>(Event const &)> untrackFunc;
        std::unique_ptr<v1::Detail::IFactoryState> factory; // only for a factory, which has no trackFunc and untrackFunc
    };

    struct DependencyTrackerKey final {
        DependencyTrackerKey(std::string_view name, NameHashType nameHash) : interfaceName(name), interfaceNameHash(nameHash) {}

        bool operator==(DependencyTrackerKey const &dtk) const noexcept {
            return dtk.interfaceNameHash == interfaceNameHash;
        }

        bool operator==(NameHashType hash) const noexcept {
            return hash == interfaceNameHash;
        }

        std::string_view interfaceName;
        NameHashType interfaceNameHash;
    };

    struct DependencyTrackerKeyHash final {
        using is_transparent = void;
        using is_avalanching = void;

        auto operator()(DependencyTrackerKey const& x) const noexcept -> uint64_t {
            return ankerl::unordered_dense::detail::wyhash::hash(x.interfaceNameHash);
        }

        auto operator()(NameHashType hash) const noexcept -> uint64_t {
            return ankerl::unordered_dense::detail::wyhash::hash(hash);
        }
    };
}
