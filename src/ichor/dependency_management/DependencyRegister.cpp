#include <ichor/dependency_management/DependencyRegister.h>
#include <algorithm>

namespace Ichor {

    [[nodiscard]]
    auto DependencyRegister::begin() -> typename decltype(_registrations)::iterator {
        return std::begin(_registrations);
    }

    [[nodiscard]]
    auto DependencyRegister::begin() const noexcept -> typename decltype(_registrations)::const_iterator {
        return std::cbegin(_registrations);
    }

    [[nodiscard]]
    auto DependencyRegister::end() -> typename decltype(_registrations)::iterator {
        return std::end(_registrations);
    }

    [[nodiscard]]
    auto DependencyRegister::end() const noexcept -> typename decltype(_registrations)::const_iterator {
        return std::cend(_registrations);
    }

    using PairType = std::pair<uint64_t, const std::tuple<Dependency, std::function<void(v1::NeverNull<void*>, IService&)>, std::function<void(v1::NeverNull<void*>, IService&)>, tl::optional<Properties>, Select>>;

    namespace {
        // Registrations of the same interface are next to each other in the multimap, in the same order as when iterating over all of it
        [[nodiscard]] bool takes(Dependency const &dep, bool satisfied) noexcept {
            return (dep.flags & DependencyFlags::ALLOW_MULTIPLE) == DependencyFlags::ALLOW_MULTIPLE || (satisfied && dep.satisfied > 0) || (!satisfied && dep.satisfied == 0);
        }

        template <typename Registrations>
        [[nodiscard]] auto findIn(Registrations &registrations, NameHashType hash, bool satisfied) noexcept {
            auto [first, last] = registrations.equal_range(hash);
            auto const it = std::find_if(first, last, [satisfied](auto const &node) noexcept {
                return takes(std::get<Dependency>(node.second), satisfied);
            });
            return it == last ? registrations.end() : it;
        }
    }

    [[nodiscard]]
    bool DependencyRegister::contains(const Dependency &dependency) const noexcept {
        return _registrations.contains(dependency.interfaceNameHash);
    }

    [[nodiscard]]
    auto DependencyRegister::find(const Dependency &dependency, bool satisfied) const noexcept -> typename decltype(_registrations)::const_iterator  {
        return findIn(_registrations, dependency.interfaceNameHash, satisfied);
    }

    [[nodiscard]]
    auto DependencyRegister::find(const Dependency &dependency, bool satisfied) noexcept -> typename decltype(_registrations)::iterator  {
        return findIn(_registrations, dependency.interfaceNameHash, satisfied);
    }

    [[nodiscard]]
    auto DependencyRegister::find(NameHashType hash, bool satisfied) const noexcept -> typename decltype(_registrations)::const_iterator  {
        return findIn(_registrations, hash, satisfied);
    }

    [[nodiscard]]
    auto DependencyRegister::find(NameHashType hash, bool satisfied) noexcept -> typename decltype(_registrations)::iterator  {
        return findIn(_registrations, hash, satisfied);
    }

    [[nodiscard]]
    auto DependencyRegister::find(NameHashType hash) const noexcept -> typename decltype(_registrations)::const_iterator  {
        return _registrations.equal_range(hash).first;
    }

    [[nodiscard]]
    auto DependencyRegister::find(NameHashType hash) noexcept -> typename decltype(_registrations)::iterator  {
        return _registrations.equal_range(hash).first;
    }

    [[nodiscard]]
    size_t DependencyRegister::size() const noexcept {
        return _registrations.size();
    }

    [[nodiscard]]
    bool DependencyRegister::empty() const noexcept {
        return _registrations.empty();
    }

    [[nodiscard]]
    bool DependencyRegister::allSatisfied() const noexcept {
        return std::ranges::all_of(*this, [](PairType const &node) noexcept {
            auto const &dep = std::get<Dependency>(node.second);
            return dep.satisfied > 0 || (dep.flags & DependencyFlags::REQUIRED) == DependencyFlags::NONE;
        });
    }
}
