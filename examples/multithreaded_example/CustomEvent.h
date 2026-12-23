#pragma once

#include <ichor/events/Event.h>

namespace Ichor {
    struct CustomEvent final : public Event {
        constexpr explicit CustomEvent(uint64_t _id, ServiceIdType _originatingService, Deadline _deadline) noexcept :
                Event(_id, _originatingService, _deadline) {}
        constexpr ~CustomEvent() final = default;

        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr std::string_view get_name() const noexcept final {
            return NAME;
        }
        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr NameHashType get_type() const noexcept final {
            return TYPE;
        }

        static constexpr NameHashType TYPE = typeNameHash<CustomEvent>();
        static constexpr std::string_view NAME = typeName<CustomEvent>();
    };
}
