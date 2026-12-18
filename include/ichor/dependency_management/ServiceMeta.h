#pragma once

#include <ichor/Common.h>
#include <ichor/dependency_management/TemplatedFilter.h>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace Ichor {
    namespace v1::Detail {
        /// The type a label is stored as: string literals and std::string_views as std::string
        template <typename T>
        using LabelValue = std::conditional_t<std::is_convertible_v<T, std::string_view>, std::string, std::remove_cvref_t<T>>;

        template <typename T>
        [[nodiscard]] Ichor::v1::any makeLabelValue(T &&value) {
            using V = LabelValue<T>;
            static_assert(std::is_copy_constructible_v<V>, "labels need a copyable value");

            if constexpr (fmt::is_formattable<V>::value) {
                return Ichor::v1::make_any<V>(std::forward<T>(value));
            } else {
                return Ichor::v1::make_unformattable_any<V>(std::forward<T>(value));
            }
        }
    }

    /// What Ichor knows about a service to decide which services it is injected into. Given when the service is created, it can't change
    /// afterwards: the DependencyManager indexes it. The settings of the service itself are its Properties and/or its Config, which Ichor
    /// doesn't look at.
    ///
    ///     dm.createServiceManager<Storage, IStorage>(Properties{...}, ServiceMeta{}.label("region", "eu").label("replica", false));
    class ServiceMeta final {
    public:
        ServiceMeta() noexcept = default;
        ServiceMeta(ServiceMeta const &) = delete;
        ServiceMeta(ServiceMeta &&) noexcept = default;
        ServiceMeta &operator=(ServiceMeta const &) = delete;
        ServiceMeta &operator=(ServiceMeta &&) noexcept = default;
        ~ServiceMeta() = default;

        /// Something other services can select this one by, see Select::where(). Replaces an earlier label with the same key. String literals
        /// and std::string_views are stored as std::string.
        template <typename T>
        [[nodiscard]] ServiceMeta label(std::string_view key, T &&value) && {
            data()._labels.insert_or_assign(std::string{key}, v1::Detail::makeLabelValue(std::forward<T>(value)));
            return std::move(*this);
        }

        /// Only offer the service to the services that match, see ichor/Filter.h for entries. If the requesting service can do the choosing,
        /// a label and a Select are faster: those are indexed.
        template <typename T>
        [[nodiscard]] ServiceMeta filter(T &&entry) && {
            if constexpr (std::is_same_v<std::remove_cvref_t<T>, Filter>) {
                data()._filter = std::forward<T>(entry);
            } else {
                data()._filter = Filter{std::forward<T>(entry)};
            }
            return std::move(*this);
        }

        /// Dependencies that take one provider prefer one with a higher rank (0 by default, can be negative) when they choose from several active
        /// ones. A service that already has one keeps it when a higher one becomes active: changing it would mean restarting the service.
        [[nodiscard]] ServiceMeta rank(int64_t value) && {
            data()._rank = value;
            return std::move(*this);
        }

        [[nodiscard]] int64_t rank() const noexcept {
            return _data == nullptr ? 0 : _data->_rank;
        }

        [[nodiscard]] Properties const &labels() const {
            static Properties const noLabels{};
            return _data == nullptr ? noLabels : _data->_labels;
        }

        /// nullptr if the service is offered to every service that requests it
        [[nodiscard]] Filter const *filter() const noexcept {
            return _data == nullptr || !_data->_filter ? nullptr : &*_data->_filter;
        }

    private:
        struct Data final {
            Properties _labels{};
            tl::optional<Filter> _filter{};
            int64_t _rank{};
        };

        Data &data() {
            if(_data == nullptr) {
                _data = std::make_unique<Data>();
            }
            return *_data;
        }

        // Most services have none of them: they only pay for a pointer
        std::unique_ptr<Data> _data{};
    };
}
