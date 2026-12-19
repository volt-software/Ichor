#pragma once

#include <ichor/ConstevalHash.h>
#include <ichor/dependency_management/ConstructorInjectionService.h>
#include <ichor/dependency_management/Dependencies.h>
#include <fmt/format.h>
#include <array>
#include <string>
#include <tuple>
#include <utility>
#include <variant>

// The services of a program as a type, to check at compile time that each of them can start, and to draw them:
//
//     using Services = ServiceGraph<
//         ServiceNode<CoutFrameworkLogger, IFrameworkLogger>,
//         ServiceNode<LoggerFactory<CoutLogger>, ILoggerFactory>,
//         ServiceNode<MyService>>;
//     static_assert(Services::check());

namespace Ichor {
    /// A service created with createServiceManager<Impl, Interfaces...>()
    template <typename Impl, typename... Interfaces>
    struct ServiceNode final {
        using ImplType = Impl;

        [[nodiscard]] static constexpr bool provides(uint64_t interfaceHash) noexcept {
            if(((typeNameHash<Interfaces>() == interfaceHash) || ...)) {
                return true;
            }
            if constexpr (requires { Impl::Creates::contains(interfaceHash); }) {
                return Impl::Creates::contains(interfaceHash);
            } else {
                return false;
            }
        }
    };

    /// Interfaces that something else than a service in the graph provides, e.g. ProvidedInterfaces<IIOUringQueue> when using an IOUringQueue
    template <typename... Interfaces>
    struct ProvidedInterfaces final {
        using ImplType = ProvidedInterfaces;
        using Dependencies = Ichor::Dependencies<>;

        [[nodiscard]] static constexpr bool provides(uint64_t interfaceHash) noexcept {
            return ((typeNameHash<Interfaces>() == interfaceHash) || ...);
        }
    };

    namespace v1::Detail {
        template <typename Variant>
        struct RequiredOfVariant;
        template <typename... Pointers>
        struct RequiredOfVariant<std::variant<Pointers...>> final {
            using type = Dependencies<Required<std::remove_pointer_t<Pointers>>...>;
        };

        template <typename... First, typename... Second>
        [[nodiscard]] consteval Dependencies<First..., Second...> concatenated(Dependencies<First...>, Dependencies<Second...>) {
            return {};
        }

        /// The Dependencies of a service: declared by it, or the parameters of its constructor with constructor injection
        template <typename Impl>
        [[nodiscard]] consteval auto dependenciesOf() {
            if constexpr (requires { typename Impl::RegisteredDependencies; }) {
                if constexpr (DeclaresDependencies<Impl>) {
                    return concatenated(typename Impl::Dependencies{}, typename Impl::RegisteredDependencies{});
                } else {
                    return typename Impl::RegisteredDependencies{};
                }
            } else if constexpr (DeclaresDependencies<Impl>) {
                return typename Impl::Dependencies{};
            } else if constexpr (DerivedTemplated<Impl, AdvancedService>) {
                static_assert(!RequestsDependencies<Impl>, "this service registers its dependencies in its constructor: declare them with `using Dependencies = Ichor::Dependencies<...>` instead, or list them in `using RegisteredDependencies`, to use it in a ServiceGraph");
                return Dependencies<>{};
            } else if constexpr (HasConstructorInjectionDependencies<Impl>) {
                return typename RequiredOfVariant<refl::as_variant<Impl>>::type{};
            } else {
                return Dependencies<>{};
            }
        }

        template <typename Impl, typename Interface, bool CAN_START>
        struct RequiredDependency final {
            static_assert(CAN_START, "no service that can start provides this required dependency: it is missing, or they require each other");
            static constexpr bool value = CAN_START;
        };
    }

    /// Nodes: the ServiceNodes of a program. It doesn't know about what only exists at run time: a Select or filter that doesn't match, a factory
    /// that declines a request, a start() that fails.
    template <typename... Nodes>
    class ServiceGraph final {
    public:
        static constexpr std::size_t size = sizeof...(Nodes);

        /// Whether every service can start: each of its required dependencies is provided by a service that can start
        [[nodiscard]] static constexpr bool canStart() noexcept {
            bool all{true};
            for(bool const can : _canStart) {
                all = all && can;
            }
            return all;
        }

        /// canStart(), but instead of returning false it doesn't compile, naming the services and interfaces it goes wrong for
        [[nodiscard]] static consteval bool check() {
            return (checkNode<Nodes>() && ...);
        }

        /// The required dependencies that keep services from starting, one per line. Empty if there are none.
        [[nodiscard]] static std::string problems() {
            std::string ret;
            forEachDependency([&ret]<typename Node, typename Interface, DependencyFlags FLAGS>(std::size_t, Node, DeclaredDependency<Interface, FLAGS>) {
                if(DeclaredDependency<Interface, FLAGS>::required && !providedByStartable(typeNameHash<Interface>(), _canStart)) {
                    fmt::format_to(std::back_inserter(ret), "{} requires {}, which no service that can start provides\n", typeName<typename Node::ImplType>(), typeName<Interface>());
                }
            });
            return ret;
        }

        /// A Mermaid flowchart (mermaid.js.org) with an arrow from each service to the services it gets its dependencies from, dotted for those it
        /// doesn't require
        [[nodiscard]] static std::string toMermaid() {
            std::string ret{"flowchart TD\n"};
            std::size_t i{};
            (fmt::format_to(std::back_inserter(ret), "    s{}[\"{}\"]\n", i++, escaped(typeName<typename Nodes::ImplType>())), ...);
            forEachDependency([&ret]<typename Node, typename Interface, DependencyFlags FLAGS>(std::size_t index, Node, DeclaredDependency<Interface, FLAGS>) {
                std::size_t provider{};
                auto const arrow = [&](bool provides) {
                    if(provides) {
                        fmt::format_to(std::back_inserter(ret), "    s{} {}|\"{}\"| s{}\n", index, DeclaredDependency<Interface, FLAGS>::required ? "-->" : "-.->", escaped(typeName<Interface>()), provider);
                    }
                    provider++;
                };
                (arrow(Nodes::provides(typeNameHash<Interface>())), ...);
            });
            return ret;
        }

    private:
        using StartArray = std::array<bool, size>;

        /// Every event loop provides these itself
        [[nodiscard]] static constexpr bool builtIn(uint64_t interfaceHash) noexcept {
            return interfaceHash == typeNameHash<IService>() || interfaceHash == typeNameHash<DependencyManager>() || interfaceHash == typeNameHash<IEventQueue>();
        }

        [[nodiscard]] static constexpr bool providedByStartable(uint64_t interfaceHash, StartArray const &canStart) noexcept {
            std::size_t i{};
            return builtIn(interfaceHash) || ((canStart[i++] && Nodes::provides(interfaceHash)) || ...);
        }

        template <typename Node>
        [[nodiscard]] static constexpr bool satisfied(StartArray const &canStart) noexcept {
            bool ret{true};
            v1::Detail::dependenciesOf<typename Node::ImplType>().forEach([&]<typename Interface, DependencyFlags FLAGS>(DeclaredDependency<Interface, FLAGS>) {
                ret = ret && (!DeclaredDependency<Interface, FLAGS>::required || providedByStartable(typeNameHash<Interface>(), canStart));
            });
            return ret;
        }

        [[nodiscard]] static consteval StartArray computeCanStart() {
            StartArray canStart{};
            // Each round, at least one more can start, or none of the remaining ones can
            for(std::size_t round = 0; round < size; round++) {
                std::size_t i{};
                ((canStart[i] = satisfied<Nodes>(canStart), i++), ...);
            }
            return canStart;
        }

        template <typename Node>
        [[nodiscard]] static consteval bool checkNode() {
            return []<typename... Interfaces, DependencyFlags... FLAGS>(Dependencies<DeclaredDependency<Interfaces, FLAGS>...>) {
                return (v1::Detail::RequiredDependency<typename Node::ImplType, Interfaces, !DeclaredDependency<Interfaces, FLAGS>::required || providedByStartable(typeNameHash<Interfaces>(), _canStart)>::value && ...);
            }(v1::Detail::dependenciesOf<typename Node::ImplType>());
        }

        template <typename Fn>
        static void forEachDependency(Fn &&fn) {
            std::size_t i{};
            auto const ofNode = [&]<typename Node>(Node node) {
                v1::Detail::dependenciesOf<typename Node::ImplType>().forEach([&](auto dependency) {
                    fn(i, node, dependency);
                });
                i++;
            };
            (ofNode(Nodes{}), ...);
        }

        /// Names of templates have < and >
        [[nodiscard]] static std::string escaped(std::string_view name) {
            std::string ret;
            for(char const c : name) {
                if(c == '<') {
                    ret += "&lt;";
                } else if(c == '>') {
                    ret += "&gt;";
                } else {
                    ret += c;
                }
            }
            return ret;
        }

        static constexpr StartArray _canStart = computeCanStart();
    };
}
