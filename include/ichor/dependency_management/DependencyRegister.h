#pragma once

#include <ichor/Assert.h>
#include <ichor/dependency_management/Dependency.h>
#include <ichor/dependency_management/Dependencies.h>
#include <ichor/stl/NeverAlwaysNull.h>
#include <ichor/Concepts.h>
#include <ichor/dependency_management/IService.h>
#include <ichor/dependency_management/Select.h>
#include <tl/optional.h>

namespace Ichor {
    template <typename T>
    class AdvancedService;

    class DependencyManager;
    class IEventQueue;

    struct DependencyRegister final {

        /// Requests Interface. props: properties of the request, which factories and trackers get. select: which providers it takes,
        /// see Select (any by default).
        template<typename Interface, DerivedTemplated<AdvancedService> Impl>
        void registerDependency(Impl *svc, DependencyFlags flags, tl::optional<Properties> props = {}, Select select = {}) {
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

            _hasSelects = _hasSelects || !select.empty();
            _registrations.emplace(typeNameHash<Interface>(), std::make_tuple(
                    Dependency{typeNameHash<Interface>(), typeName<Interface>(), flags, 0},
                    InjectFunction{svc, [](void *context, v1::NeverNull<void*> dep, IService& isvc) {
                        auto *impl = static_cast<Impl *>(context);
                        ScopedServiceProxy<Interface*> proxy{reinterpret_cast<Interface*>(dep.get()), isvc.getServiceId()};
                        impl->addDependencyInstance(std::move(proxy), isvc);
                    }},
                    InjectFunction{svc, [](void *context, v1::NeverNull<void*> dep, IService& isvc) {
                        auto *impl = static_cast<Impl *>(context);
                        ScopedServiceProxy<Interface*> proxy{reinterpret_cast<Interface*>(dep.get()), isvc.getServiceId()};
                        impl->removeDependencyInstance(std::move(proxy), isvc);
                    }},
                    std::move(props),
                    std::move(select)));
        }

        template<typename Interface, DerivedTemplated<AdvancedService> Impl>
        void registerDependency(Impl *svc, DependencyFlags flags, Select select) {
            registerDependency<Interface>(svc, flags, tl::optional<Properties>{}, std::move(select));
        }

        /// Registers the Dependencies a service declares, see Dependencies.h. Ichor does this when creating it.
        template<DeclaresDependencies Impl>
        void registerDeclaredDependencies(Impl *svc) {
            Impl::Dependencies::forEach([&]<typename Interface, DependencyFlags FLAGS>(DeclaredDependency<Interface, FLAGS>) {
                registerDependency<Interface>(svc, FLAGS);
            });
        }

        template<typename Interface, Derived<IService> Impl>
        void registerDependencyConstructor(Impl *svc) {
            static_assert(!std::is_same_v<Interface, Impl>, "Impl and interface need to be separate classes");
            static_assert(!DerivedTemplated<Interface, AdvancedService>, "Interface needs to be a non-service class.");
            ICHOR_ASSERT(!_frozen, "registerDependencyConstructor<{}>() after the service was inserted: dependencies are registered in the constructor", typeName<Interface>());

            _registrations.emplace(typeNameHash<Interface>(), std::make_tuple(
                    Dependency{typeNameHash<Interface>(), typeName<Interface>(), DependencyFlags::REQUIRED, 0},
                    InjectFunction{svc, [](void *context, v1::NeverNull<void*> dep, IService& isvc) {
                        auto *impl = static_cast<Impl *>(context);
                        if constexpr (std::is_same_v<Interface, std::remove_pointer_t<DependencyManager>> || std::is_same_v<Interface, std::remove_pointer_t<IService>> || std::is_same_v<Interface, std::remove_pointer_t<IEventQueue>>) {
                            impl->addDependencyInstance(reinterpret_cast<Interface*>(dep.get()), &isvc);
                        } else {
                            ScopedServiceProxy<Interface> proxy{v1::NeverNull<Interface*>(reinterpret_cast<Interface*>(dep.get())), isvc.getServiceId()};
                            impl->template addDependencyInstance<Interface>(proxy, &isvc);
                        }
                    }},
                    InjectFunction{svc, [](void *context, v1::NeverNull<void*> dep, IService& isvc) {
                        auto *impl = static_cast<Impl *>(context);
                        if constexpr (std::is_same_v<Interface, std::remove_pointer_t<DependencyManager>> || std::is_same_v<Interface, std::remove_pointer_t<IService>> || std::is_same_v<Interface, std::remove_pointer_t<IEventQueue>>) {
                            impl->removeDependencyInstance(reinterpret_cast<Interface*>(dep.get()), &isvc);
                        } else {
                            ScopedServiceProxy<Interface> proxy{v1::NeverNull<Interface*>(reinterpret_cast<Interface*>(dep.get())), isvc.getServiceId()};
                            impl->template removeDependencyInstance<Interface>(proxy, &isvc);
                        }
                    }},
                    tl::optional<Properties>{},
                    Select{}));
        }

        DependencyRegister() = default;
        DependencyRegister(const DependencyRegister&) = delete;
        DependencyRegister(DependencyRegister&&) noexcept = default;
        DependencyRegister& operator=(const DependencyRegister&) = delete;
        DependencyRegister& operator=(DependencyRegister&&) noexcept = default;
        ~DependencyRegister() = default;

    private:
        mutable bool _frozen{}; // only bookkeeping about the registrations, which the DependencyManager only has const access to
        bool _hasSelects{};
    public:

        std::unordered_multimap<uint64_t, std::tuple<Dependency, InjectFunction, InjectFunction, tl::optional<Properties>, Select>> _registrations;

        /// Whether a registration has a non-empty Select
        [[nodiscard]] bool hasSelects() const noexcept {
            return _hasSelects;
        }

        /// The registration of interface hash that the provider providerId fills: one that takes another provider (not satisfied yet, or
        /// ALLOW_MULTIPLE) and whose Select matches it. Those with a non-empty Select first, the others would also take providers they don't
        /// select. end() if there is none.
        [[nodiscard]]
        typename decltype(_registrations)::iterator findFor(NameHashType hash, ServiceIdType providerId, Properties const &providerLabels) noexcept {
            auto [first, last] = _registrations.equal_range(hash);
            auto withoutSelect = _registrations.end();

            for(auto it = first; it != last; ++it) {
                auto const &dep = std::get<Dependency>(it->second);
                bool const takes = (dep.flags & DependencyFlags::ALLOW_MULTIPLE) == DependencyFlags::ALLOW_MULTIPLE || dep.satisfied == 0;
                if(!takes) {
                    continue;
                }
                auto const &select = std::get<Select>(it->second);
                if(select.empty()) {
                    if(withoutSelect == _registrations.end()) {
                        withoutSelect = it;
                    }
                    continue;
                }
                if(select.matches(providerId, providerLabels)) {
                    return it;
                }
            }

            return withoutSelect;
        }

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
