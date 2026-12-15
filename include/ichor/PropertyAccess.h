#pragma once

#include <ichor/Assert.h>
#include <ichor/Common.h>
#include <string_view>

namespace Ichor::v1 {
    /// The value of property key, or nullptr if there is none or it isn't a T
    template <typename T>
    [[nodiscard]] T const * findProperty(Properties const &props, std::string_view key) noexcept {
        auto const it = props.find(key);
        if(it == props.end()) {
            return nullptr;
        }
        return any_cast<T const *>(&it->second);
    }

    /// The value of property key, which has to be there as a T: terminates with the key in the message otherwise. Unlike
    /// any_cast<T>(props["key"]), it doesn't insert an empty value for a missing key, which properties can't get after the service is created.
    template <typename T>
    [[nodiscard]] T const & getProperty(Properties const &props, std::string_view key) noexcept {
        auto const *value = findProperty<T>(props, key);
        ICHOR_ASSERT_ALWAYS(value != nullptr, "property \"{}\" is missing or isn't a {}", key, typeName<T>());
        return *value;
    }

    /// The value of property key if it is there as a T, otherwise fallback
    template <typename T>
    [[nodiscard]] T getPropertyOr(Properties const &props, std::string_view key, T fallback) {
        auto const *value = findProperty<T>(props, key);
        if(value == nullptr) {
            return fallback;
        }
        return *value;
    }
}
