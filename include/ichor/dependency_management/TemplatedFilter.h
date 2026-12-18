#pragma once

#include <ichor/CoreTypes.h>
#include <ichor/stl/ReferenceCountedPointer.h>
#include <fmt/format.h>
#include <tl/optional.h>
#include <concepts>
#include <string>
#include <type_traits>

// The Filter type itself, the entries to make one from are in ichor/Filter.h

namespace Ichor {
    class ILifecycleManager;

    class ITemplatedFilter {
    public:
        virtual ~ITemplatedFilter() noexcept = default;
        [[nodiscard]] virtual bool compareTo(ILifecycleManager const &manager) const noexcept = 0;
        [[nodiscard]] virtual std::string getDescription() const noexcept = 0;
        /// The only service this filter can match, if there is one. The DependencyManager then only offers the filtered service to that one.
        [[nodiscard]] virtual tl::optional<ServiceIdType> onlyMatchingServiceId() const noexcept {
            return {};
        }
    };

    template <typename T>
    class TemplatedFilter final : public ITemplatedFilter {
    public:
        template <typename U> requires (!std::is_same_v<std::remove_cvref_t<U>, TemplatedFilter>)
        explicit TemplatedFilter(U&& _entries) noexcept : entry(std::forward<U>(_entries)) {}
        ~TemplatedFilter() noexcept final = default;

        TemplatedFilter(const TemplatedFilter&) = default;
        TemplatedFilter(TemplatedFilter&&) noexcept = default;
        TemplatedFilter& operator=(const TemplatedFilter&) = default;
        TemplatedFilter& operator=(TemplatedFilter&&) noexcept = default;

        [[nodiscard]] bool compareTo(ILifecycleManager const &manager) const noexcept final {
            return entry.matches(manager);
        }

        [[nodiscard]] std::string getDescription() const noexcept override {
            return entry.getDescription();
        }

        /// An entry that can only match one service says so with onlyMatchingServiceId(), like ServiceIdFilterEntry
        [[nodiscard]] tl::optional<ServiceIdType> onlyMatchingServiceId() const noexcept final {
            if constexpr (requires(T const &e) { { e.onlyMatchingServiceId() } -> std::convertible_to<tl::optional<ServiceIdType>>; }) {
                return entry.onlyMatchingServiceId();
            } else {
                return {};
            }
        }

    private:
        T entry;
    };

    class Filter final {
    public:
        template <typename T> requires (!std::is_same_v<std::remove_cvref_t<T>, Filter>)
        // NOLINTNEXTLINE(bugprone-unhandled-exception-at-new): Ichor terminates on allocation failure
        explicit Filter(T&& entries) noexcept : _templatedFilter(new TemplatedFilter<std::remove_cvref_t<T>>(std::forward<T>(entries))) {}

        Filter(Filter&) = default;
        Filter(const Filter&) = default;
        Filter(Filter&&) noexcept = default;
        Filter& operator=(const Filter&) = default;
        Filter& operator=(Filter&&) noexcept = default;
        ~Filter() = default;

        [[nodiscard]] bool compareTo(ILifecycleManager const &manager) const noexcept {
            return _templatedFilter->compareTo(manager);
        }

        [[nodiscard]] std::string getDescription() const noexcept {
            return _templatedFilter->getDescription();
        }

        /// The only service this filter can match, if there is one
        [[nodiscard]] tl::optional<ServiceIdType> onlyMatchingServiceId() const noexcept {
            return _templatedFilter->onlyMatchingServiceId();
        }

        v1::ReferenceCountedPointer<ITemplatedFilter> _templatedFilter;
    };
}

template <>
struct fmt::formatter<Ichor::Filter> {
    constexpr auto parse(format_parse_context& ctx) {
        return ctx.end();
    }

    template <typename FormatContext>
    auto format(const Ichor::Filter& f, FormatContext& ctx) const {
        return fmt::format_to(ctx.out(), "{}", f.getDescription());
    }
};
