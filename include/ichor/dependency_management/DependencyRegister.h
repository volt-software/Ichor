#pragma once

#include <ichor/Assert.h>
#include <ichor/dependency_management/Dependency.h>
#include <ichor/stl/NeverAlwaysNull.h>
#include <ichor/Concepts.h>
#include <ichor/dependency_management/IService.h>
#include <tl/optional.h>

namespace Ichor {
    template <typename T>
    class AdvancedService;

    class DependencyManager;
    class IEventQueue;

    struct DependencyRegister final {

        template<typename Interface, DerivedTemplated<AdvancedService> Impl>
        void registerDependency(Impl *svc, DependencyFlags flags, tl::optional<Properties> props = {}) {
            static_assert(!std::is_same_v<Interface, Impl>, "Impl and interface need to be separate classes");
            static_assert(!DerivedTemplated<Interface, AdvancedService>, "Interface needs to be a non-service class.");
            // Some weird bug in MSVC
#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32)) || defined(__CYGWIN__)
            // Not a concept: clang 23+ checks access in a concept from the concept's context, which breaks services that keep these functions private and befriend DependencyRegister.
            static_assert(requires(Impl impl, ScopedServiceProxy<Interface*> proxy, IService& isvc) {
                { impl.addDependencyInstance(std::move(proxy), isvc) } -> std::same_as<void>;
                { impl.removeDependencyInstance(std::move(proxy), isvc) } -> std::same_as<void>;
            }, "Impl needs to implement addDependencyInstance(ScopedServiceProxy<Interface*>, IService&) and removeDependencyInstance(ScopedServiceProxy<Interface*>, IService&)");
#endif
            ICHOR_ASSERT(!_frozen, "registerDependency<{}>() after the service was inserted: dependencies are registered in the constructor", typeName<Interface>());

            _registrations.emplace(typeNameHash<Interface>(), std::make_tuple(
                    Dependency{typeNameHash<Interface>(), typeName<Interface>(), flags, 0},
                    std::function<void(v1::NeverNull<void*>, IService&)>{[svc](v1::NeverNull<void*> dep, IService& isvc){
                        ScopedServiceProxy<Interface*> proxy{reinterpret_cast<Interface*>(dep.get()), isvc.getServiceId()};
                        svc->addDependencyInstance(std::move(proxy), isvc);
                    }},
                    std::function<void(v1::NeverNull<void*>, IService&)>{[svc](v1::NeverNull<void*> dep, IService& isvc){
                        ScopedServiceProxy<Interface*> proxy{reinterpret_cast<Interface*>(dep.get()), isvc.getServiceId()};
                        svc->removeDependencyInstance(std::move(proxy), isvc);
                    }},
                    std::move(props)));
        }

        template<typename Interface, Derived<IService> Impl>
        void registerDependencyConstructor(Impl *svc) {
            static_assert(!std::is_same_v<Interface, Impl>, "Impl and interface need to be separate classes");
            static_assert(!DerivedTemplated<Interface, AdvancedService>, "Interface needs to be a non-service class.");
            ICHOR_ASSERT(!_frozen, "registerDependencyConstructor<{}>() after the service was inserted: dependencies are registered in the constructor", typeName<Interface>());

            _registrations.emplace(typeNameHash<Interface>(), std::make_tuple(
                    Dependency{typeNameHash<Interface>(), typeName<Interface>(), DependencyFlags::REQUIRED, 0},
                    std::function<void(v1::NeverNull<void*>, IService&)>{[svc](v1::NeverNull<void*> dep, IService& isvc){
                        if constexpr (std::is_same_v<Interface, std::remove_pointer_t<DependencyManager>> || std::is_same_v<Interface, std::remove_pointer_t<IService>> || std::is_same_v<Interface, std::remove_pointer_t<IEventQueue>>) {
                            svc->addDependencyInstance(reinterpret_cast<Interface*>(dep.get()), &isvc);
                        } else {
                            ScopedServiceProxy<Interface> proxy{v1::NeverNull<Interface*>(reinterpret_cast<Interface*>(dep.get())), isvc.getServiceId()};
                            svc->template addDependencyInstance<Interface>(proxy, &isvc);
                        }
                    }},
                    std::function<void(v1::NeverNull<void*>, IService&)>{[svc](v1::NeverNull<void*> dep, IService& isvc){
                        if constexpr (std::is_same_v<Interface, std::remove_pointer_t<DependencyManager>> || std::is_same_v<Interface, std::remove_pointer_t<IService>> || std::is_same_v<Interface, std::remove_pointer_t<IEventQueue>>) {
                            svc->removeDependencyInstance(reinterpret_cast<Interface*>(dep.get()), &isvc);
                        } else {
                            ScopedServiceProxy<Interface> proxy{v1::NeverNull<Interface*>(reinterpret_cast<Interface*>(dep.get())), isvc.getServiceId()};
                            svc->template removeDependencyInstance<Interface>(proxy, &isvc);
                        }
                    }},
                    tl::optional<Properties>{}));
        }

        DependencyRegister() = default;
        DependencyRegister(const DependencyRegister&) = delete;
        DependencyRegister(DependencyRegister&&) noexcept = default;
        DependencyRegister& operator=(const DependencyRegister&) = delete;
        DependencyRegister& operator=(DependencyRegister&&) noexcept = default;
        ~DependencyRegister() = default;

    private:
        mutable bool _frozen{}; // only bookkeeping about the registrations, which the DependencyManager only has const access to
    public:

        std::unordered_multimap<uint64_t, std::tuple<Dependency, std::function<void(v1::NeverNull<void*>, IService&)>, std::function<void(v1::NeverNull<void*>, IService&)>, tl::optional<Properties>>> _registrations;

        /// The DependencyManager indexes the registrations when it inserts the service, registering more afterwards is a bug (checked with hardening)
        void freeze() const noexcept {
            _frozen = true;
        }
        [[nodiscard]] bool frozen() const noexcept {
            return _frozen;
        }

        [[nodiscard]]
        typename decltype(_registrations)::iterator begin();

        [[nodiscard]]
        typename decltype(_registrations)::const_iterator begin() const noexcept;

        [[nodiscard]]
        typename decltype(_registrations)::iterator end();

        [[nodiscard]]
        typename decltype(_registrations)::const_iterator end() const noexcept;

        [[nodiscard]]
        bool contains(const Dependency &dependency) const noexcept;

        [[nodiscard]]
        typename decltype(_registrations)::const_iterator find(const Dependency &dependency, bool satisfied) const noexcept;

        [[nodiscard]]
        typename decltype(_registrations)::iterator find(const Dependency &dependency, bool satisfied) noexcept;

        [[nodiscard]]
        typename decltype(_registrations)::const_iterator find(NameHashType hash, bool satisfied) const noexcept;

        [[nodiscard]]
        typename decltype(_registrations)::iterator find(NameHashType hash, bool satisfied) noexcept;

        [[nodiscard]]
        typename decltype(_registrations)::const_iterator find(NameHashType hash) const noexcept;

        [[nodiscard]]
        typename decltype(_registrations)::iterator find(NameHashType hash) noexcept;

        [[nodiscard]]
        size_t size() const noexcept;

        [[nodiscard]]
        bool empty() const noexcept;

        [[nodiscard]]
        bool allSatisfied() const noexcept;
    };
}
