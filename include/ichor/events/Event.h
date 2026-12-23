#pragma once

#include <string_view>
#include <ichor/stl/CompilerSpecific.h>
#include <ichor/CoreTypes.h>
#include <ichor/Deadline.h>

namespace Ichor {
    struct Event {
        constexpr Event(uint64_t _id, ServiceIdType _originatingService, Deadline _deadline) noexcept : id{_id}, originatingService{_originatingService}, deadline{_deadline} {}
        constexpr Event(const Event &) = default;
        constexpr Event(Event &&) noexcept = default;
        constexpr Event &operator=(const Event &) = delete;
        constexpr Event &operator=(Event &&) noexcept = delete;
        constexpr virtual ~Event() noexcept = default;
        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr virtual std::string_view get_name() const noexcept {
            return "BaseEvent";
        }
        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr virtual uint64_t get_type() const noexcept {
            return 0;
        }
        uint64_t const id;
        ServiceIdType const originatingService;
        Deadline const deadline;
    };
}
