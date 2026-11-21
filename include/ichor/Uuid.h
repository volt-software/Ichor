#pragma once

#include <compare>
#include <cstdint>
#include <fmt/format.h>

namespace Ichor {
    /// 128-bit universally unique identifier, e.g. the global id of a service (IService::getServiceGid()).
    /// Formats as the usual 8-4-4-4-12 lowercase hexadecimal form, e.g. 0f8fad5b-d9cb-469f-a165-70867728950e.
    struct Uuid final {
        uint64_t high{};
        uint64_t low{};

        constexpr bool operator==(Uuid const &) const noexcept = default;
        constexpr std::strong_ordering operator<=>(Uuid const &) const noexcept = default;
    };
}

namespace Ichor::v1::Detail {
    /// Random (version 4) UUID. Each thread draws from its own pseudo-random generator, seeded once from std::random_device.
    /// std::random_device itself is too slow to call per service: with libstdc++ on x86 it uses RDSEED, which takes tens of microseconds
    /// per call on some CPUs and is shared between all cores, so starting services on several threads at once got slower per thread.
    [[nodiscard]] Uuid generateRandomUuid() noexcept;
}

template <>
struct fmt::formatter<Ichor::Uuid> {
    constexpr auto parse(format_parse_context& ctx) {
        return ctx.end();
    }

    template <typename FormatContext>
    auto format(const Ichor::Uuid& id, FormatContext& ctx) const {
        return fmt::format_to(ctx.out(), "{:08x}-{:04x}-{:04x}-{:04x}-{:012x}", id.high >> 32u, (id.high >> 16u) & 0xFFFFu, id.high & 0xFFFFu, id.low >> 48u, id.low & 0xFFFF'FFFF'FFFFu);
    }
};
