#include "Common.h"
#include "FakeLifecycleManager.h"
#include <ichor/Filter.h>
#include "../examples/factory_example/FactoryService.h"

struct Interface1{};
struct Interface2{};

using namespace Ichor;
using namespace Ichor::v1;

TEST_CASE("FilterTests: PropertiesFilterEntry") {
    {
        PropertiesFilterEntry<bool, false> f{"TestProp", true};
        FakeLifecycleManager fm;
        REQUIRE(!f.matches(fm));
        fm._properties.emplace("TestProp", Ichor::v1::make_any<int>(5));
        REQUIRE(!f.matches(fm));
        fm._properties.clear();
        fm._properties.emplace("TestProp", Ichor::v1::make_any<bool>(false));
        REQUIRE(!f.matches(fm));
        fm._properties.clear();
        fm._properties.emplace("TestProp", Ichor::v1::make_any<bool>(true));
        REQUIRE(f.matches(fm));
        fm._properties.clear();
    }
    {
        PropertiesFilterEntry<bool, true> f{"TestProp", true};
        FakeLifecycleManager fm;
        REQUIRE(f.matches(fm));
        fm._properties.emplace("TestProp", Ichor::v1::make_any<int>(5));
        REQUIRE(f.matches(fm));
        fm._properties.clear();
        fm._properties.emplace("TestProp", Ichor::v1::make_any<bool>(false));
        REQUIRE(!f.matches(fm));
        fm._properties.clear();
        fm._properties.emplace("TestProp", Ichor::v1::make_any<bool>(true));
        REQUIRE(f.matches(fm));
        fm._properties.clear();
    }
}

TEST_CASE("FilterTests: Filter copies an lvalue entry") {
    PropertiesFilterEntry<int, false> entry{"TestProp", 5};
    Filter filter{entry};
    entry.val = 6;

    FakeLifecycleManager fm;
    fm._properties.emplace("TestProp", Ichor::v1::make_any<int>(5));
    REQUIRE(filter.compareTo(fm));
}

TEST_CASE("FilterTests: factory example ScopeFilterEntry") {
    ScopeFilterEntry entry{"scope_one"};
    FakeLifecycleManager fm;
    REQUIRE(!entry.matches(fm));
    // A scope that isn't a string doesn't match, rather than throw out of the noexcept matches()
    fm._properties.emplace("scope", Ichor::v1::make_any<int>(5));
    REQUIRE(!entry.matches(fm));
    fm._properties.clear();
    fm._properties.emplace("scope", Ichor::v1::make_any<std::string>("scope_one"));
    REQUIRE(entry.matches(fm));
}

TEST_CASE("FilterTests: DependencyPropertiesFilterEntry") {
    {
        DependencyPropertiesFilterEntry<Interface1, bool, false> f{"TestProp", true};
        FakeLifecycleManager fm;
        DependencyRegister dr;
        REQUIRE(!f.matches(fm));
        fm._dependencyRegistry = &dr;
        REQUIRE(!f.matches(fm));
        dr._registrations.emplace(
            typeNameHash<Interface1>(),
            std::make_tuple(
                Dependency{typeNameHash<Interface1>(), typeName<Interface1>(), DependencyFlags::NONE, 0},
                std::function<void(NeverNull<void*>, IService&)>{},
                std::function<void(NeverNull<void*>, IService&)>{},
                tl::optional<Properties>{})
            );
        REQUIRE(!f.matches(fm));
        dr._registrations.emplace(
            typeNameHash<Interface1>(),
            std::make_tuple(
                Dependency{typeNameHash<Interface1>(), typeName<Interface1>(), DependencyFlags::NONE, 0},
                std::function<void(NeverNull<void*>, IService&)>{},
                std::function<void(NeverNull<void*>, IService&)>{},
                Properties{})
            );
        REQUIRE(!f.matches(fm));
        dr._registrations.clear();
        dr._registrations.emplace(
            typeNameHash<Interface1>(),
            std::make_tuple(
                Dependency{typeNameHash<Interface1>(), typeName<Interface1>(), DependencyFlags::NONE, 0},
                std::function<void(NeverNull<void*>, IService&)>{},
                std::function<void(NeverNull<void*>, IService&)>{},
                Properties{{"TestProp", Ichor::v1::make_any<int>(5)}})
            );
        REQUIRE(!f.matches(fm));
        dr._registrations.clear();
        dr._registrations.emplace(
            typeNameHash<Interface1>(),
            std::make_tuple(
                Dependency{typeNameHash<Interface1>(), typeName<Interface1>(), DependencyFlags::NONE, 0},
                std::function<void(NeverNull<void*>, IService&)>{},
                std::function<void(NeverNull<void*>, IService&)>{},
                Properties{{"TestProp", Ichor::v1::make_any<bool>(false)}})
            );
        REQUIRE(!f.matches(fm));
        dr._registrations.clear();
        dr._registrations.emplace(
            typeNameHash<Interface1>(),
            std::make_tuple(
                Dependency{typeNameHash<Interface1>(), typeName<Interface1>(), DependencyFlags::NONE, 0},
                std::function<void(NeverNull<void*>, IService&)>{},
                std::function<void(NeverNull<void*>, IService&)>{},
                Properties{{"TestProp", Ichor::v1::make_any<bool>(true)}})
            );
        REQUIRE(f.matches(fm));
        dr._registrations.clear();
        dr._registrations.emplace(
            typeNameHash<Interface2>(),
            std::make_tuple(
                Dependency{typeNameHash<Interface2>(), typeName<Interface2>(), DependencyFlags::NONE, 0},
                std::function<void(NeverNull<void*>, IService&)>{},
                std::function<void(NeverNull<void*>, IService&)>{},
                Properties{{"TestProp", Ichor::v1::make_any<bool>(true)}})
            );
        REQUIRE(!f.matches(fm));
    }
    {
        DependencyPropertiesFilterEntry<Interface1, bool, true> f{"TestProp", true};
        FakeLifecycleManager fm;
        DependencyRegister dr;
        REQUIRE(f.matches(fm));
        fm._dependencyRegistry = &dr;
        REQUIRE(f.matches(fm));
        dr._registrations.emplace(
            typeNameHash<Interface1>(),
            std::make_tuple(
                Dependency{typeNameHash<Interface1>(), typeName<Interface1>(), DependencyFlags::NONE, 0},
                std::function<void(NeverNull<void*>, IService&)>{},
                std::function<void(NeverNull<void*>, IService&)>{},
                tl::optional<Properties>{})
            );
        REQUIRE(f.matches(fm));
        dr._registrations.emplace(
            typeNameHash<Interface1>(),
            std::make_tuple(
                Dependency{typeNameHash<Interface1>(), typeName<Interface1>(), DependencyFlags::NONE, 0},
                std::function<void(NeverNull<void*>, IService&)>{},
                std::function<void(NeverNull<void*>, IService&)>{},
                Properties{})
            );
        REQUIRE(f.matches(fm));
        dr._registrations.clear();
        dr._registrations.emplace(
            typeNameHash<Interface1>(),
            std::make_tuple(
                Dependency{typeNameHash<Interface1>(), typeName<Interface1>(), DependencyFlags::NONE, 0},
                std::function<void(NeverNull<void*>, IService&)>{},
                std::function<void(NeverNull<void*>, IService&)>{},
                Properties{{"TestProp", Ichor::v1::make_any<int>(5)}})
            );
        REQUIRE(f.matches(fm));
        dr._registrations.clear();
        dr._registrations.emplace(
            typeNameHash<Interface1>(),
            std::make_tuple(
                Dependency{typeNameHash<Interface1>(), typeName<Interface1>(), DependencyFlags::NONE, 0},
                std::function<void(NeverNull<void*>, IService&)>{},
                std::function<void(NeverNull<void*>, IService&)>{},
                Properties{{"TestProp", Ichor::v1::make_any<bool>(false)}})
            );
        REQUIRE(!f.matches(fm));
        dr._registrations.clear();
        dr._registrations.emplace(
            typeNameHash<Interface1>(),
            std::make_tuple(
                Dependency{typeNameHash<Interface1>(), typeName<Interface1>(), DependencyFlags::NONE, 0},
                std::function<void(NeverNull<void*>, IService&)>{},
                std::function<void(NeverNull<void*>, IService&)>{},
                Properties{{"TestProp", Ichor::v1::make_any<bool>(true)}})
            );
        REQUIRE(f.matches(fm));
        dr._registrations.clear();
        dr._registrations.emplace(
            typeNameHash<Interface2>(),
            std::make_tuple(
                Dependency{typeNameHash<Interface2>(), typeName<Interface2>(), DependencyFlags::NONE, 0},
                std::function<void(NeverNull<void*>, IService&)>{},
                std::function<void(NeverNull<void*>, IService&)>{},
                Properties{{"TestProp", Ichor::v1::make_any<bool>(true)}})
            );
        REQUIRE(f.matches(fm));
    }
}

namespace {
    /// An entry of the user's that can only match one service, returning it as a plain ServiceIdType
    struct OnlyServiceEntry final {
        [[nodiscard]] bool matches(ILifecycleManager const &manager) const noexcept {
            return manager.serviceId() == id;
        }

        [[nodiscard]] std::string getDescription() const noexcept {
            return fmt::format("OnlyServiceEntry {}", id);
        }

        [[nodiscard]] ServiceIdType onlyMatchingServiceId() const noexcept {
            return id;
        }

        ServiceIdType id;
    };
}

TEST_CASE("FilterTests: only filters that can match one service say which one") {
    REQUIRE(Filter{ServiceIdFilterEntry{ServiceIdType{5}}}.onlyMatchingServiceId() == ServiceIdType{5});
    REQUIRE(Filter{OnlyServiceEntry{ServiceIdType{6}}}.onlyMatchingServiceId() == ServiceIdType{6});
    REQUIRE(!Filter{PropertiesFilterEntry<bool, false>{"TestProp", true}}.onlyMatchingServiceId().has_value());
}
