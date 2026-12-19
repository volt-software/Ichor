#pragma once

#include <ichor/ConstevalHash.h>
#include <ichor/CoreTypes.h>
#include <ichor/dependency_management/Dependency.h>
#include <ichor/ScopedServiceProxy.h>
#include <ichor/stl/NeverAlwaysNull.h>
#include <concepts>
#include <type_traits>

// Declaring the dependencies of a service as a type, instead of registering them in its constructor:
//
//     class MyService final : public AdvancedService<MyService> {
//     public:
//         using Dependencies = Ichor::Dependencies<Required<ILogger>, Optional<IClock>, Many<IPlugin>>;
//         explicit MyService(Properties props) : AdvancedService(std::move(props)) {}
//         ...
//
// That makes them known at compile time: see ServiceGraph.h to check the services of a program and to draw them. Dependencies that are only known
// at run time (or that have a Select or properties) can still be registered with a DependencyRegister in the constructor, also in addition. If a
// service always registers them, `using RegisteredDependencies = Ichor::Dependencies<...>` tells the ServiceGraph about them, without Ichor
// registering them again.

namespace Ichor {
    class IService;

    template <typename Interface, DependencyFlags FLAGS>
    struct DeclaredDependency final {
        using InterfaceType = Interface;
        static constexpr DependencyFlags flags = FLAGS;
        static constexpr bool required = (FLAGS & DependencyFlags::REQUIRED) == DependencyFlags::REQUIRED;
    };

    /// One provider, the service only runs while it has it
    template <typename Interface>
    using Required = DeclaredDependency<Interface, DependencyFlags::REQUIRED>;
    /// One provider, if there is any
    template <typename Interface>
    using Optional = DeclaredDependency<Interface, DependencyFlags::NONE>;
    /// All providers there are, if any
    template <typename Interface>
    using Many = DeclaredDependency<Interface, DependencyFlags::ALLOW_MULTIPLE>;
    /// All providers there are, the service only runs while it has at least one
    template <typename Interface>
    using AtLeastOne = DeclaredDependency<Interface, DependencyFlags::REQUIRED | DependencyFlags::ALLOW_MULTIPLE>;

    template <typename... Declared>
    struct Dependencies final {
        template <typename Fn>
        static constexpr void forEach(Fn &&fn) {
            (fn(Declared{}), ...);
        }
    };

    /// The interfaces a service creates providers of with registerFactory(), declared as `using Creates = Ichor::Creates<ILogger>;`
    template <typename... Interfaces>
    struct Creates final {
        [[nodiscard]] static constexpr bool contains(uint64_t interfaceHash) noexcept {
            return ((typeNameHash<Interfaces>() == interfaceHash) || ...);
        }
    };

    namespace v1::Detail {
        template <typename T>
        struct IsDependencies final : std::false_type {};
        template <typename... Declared>
        struct IsDependencies<Dependencies<Declared...>> final : std::true_type {};
    }

    template <typename ImplT>
    concept DeclaresDependencies = requires { typename ImplT::Dependencies; } && v1::Detail::IsDependencies<typename ImplT::Dependencies>::value;

    /// Injects a provider into a service, or removes it from it. Two pointers, unlike a std::function.
    class InjectFunction final {
    public:
        using Function = void (*)(void *context, v1::NeverNull<void*> provider, IService &isvc);

        constexpr InjectFunction() noexcept = default;
        constexpr InjectFunction(void *context, Function function) noexcept : _context(context), _function(function) {}

        /// Refers to fn, which has to outlive this
        template <typename Fn> requires (!std::same_as<std::remove_cvref_t<Fn>, InjectFunction> && std::invocable<Fn &, v1::NeverNull<void*>, IService &>)
        explicit InjectFunction(Fn &fn) noexcept : _context(&fn), _function([](void *context, v1::NeverNull<void*> provider, IService &isvc) { (*static_cast<Fn *>(context))(provider, isvc); }) {}

        void operator()(v1::NeverNull<void*> provider, IService &isvc) const {
            _function(_context, provider, isvc);
        }

    private:
        void *_context{};
        Function _function{};
    };
}
