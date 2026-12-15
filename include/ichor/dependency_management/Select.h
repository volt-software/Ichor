#pragma once

#include <ichor/Common.h>
#include <ichor/CoreTypes.h>
#include <ichor/ConstevalHash.h>
#include <tl/optional.h>
#include <fmt/format.h>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace Ichor {
    /// Which providers a service wants for a dependency, given to DependencyRegister::registerDependency(): equality on the properties of
    /// providers, or one provider by id. An empty one (the default) takes any provider. The provider's own Filter, if it has one, has to match
    /// as well.
    ///
    ///     reg.registerDependency<IStorage>(this, DependencyFlags::REQUIRED, {}, Select::where("region", "eu"s).andWhere("replica", false));
    ///
    /// The DependencyManager indexes them: a service with a Select doesn't get offered all providers of the interface.
    class Select final {
    public:
        /// A condition on one property of a provider
        struct Label final {
            std::string key;
            Ichor::v1::any value;
            /// typeNameHash of the type of value: a provider's property of another type doesn't match
            uint64_t typeHash;
            /// Hash of a property holding that type, for the DependencyManager's index
            uint64_t (*hash)(Ichor::v1::any const &) noexcept;
            /// Whether a property holding that type equals value
            bool (*equals)(Ichor::v1::any const &property, Ichor::v1::any const &value) noexcept;
        };

        Select() noexcept = default;
        Select(Select const &o) : _data(o._data == nullptr ? nullptr : std::make_unique<Data>(*o._data)) {}
        Select(Select &&) noexcept = default;
        Select &operator=(Select const &o) {
            if(this != &o) {
                _data = o._data == nullptr ? nullptr : std::make_unique<Data>(*o._data);
            }
            return *this;
        }
        Select &operator=(Select &&) noexcept = default;
        ~Select() = default;

        /// Providers whose property key holds a value of the same type, equal to value. String literals and std::string_views are compared as
        /// std::string. The type needs an ankerl::unordered_dense::hash and operator==.
        template <typename T>
        [[nodiscard]] static Select where(std::string_view key, T &&value) {
            Select s;
            s.addLabel(key, std::forward<T>(value));
            return s;
        }

        /// And also that one
        template <typename T>
        [[nodiscard]] Select andWhere(std::string_view key, T &&value) && {
            addLabel(key, std::forward<T>(value));
            return std::move(*this);
        }

        /// Only the provider with this id
        [[nodiscard]] static Select serviceId(ServiceIdType id) noexcept {
            Select s;
            s.data()._serviceId = id;
            return s;
        }

        [[nodiscard]] bool empty() const noexcept {
            return _data == nullptr;
        }

        /// Whether a provider with this id and these properties is selected
        [[nodiscard]] bool matches(ServiceIdType providerId, Properties const &providerProperties) const noexcept {
            if(_data == nullptr) {
                return true;
            }
            if(_data->_serviceId && *_data->_serviceId != providerId) {
                return false;
            }

            for(auto const &label : _data->_labels) {
                auto const property = providerProperties.find(label.key);
                if(property == providerProperties.end() || property->second.type_hash() != label.typeHash || !label.equals(property->second, label.value)) {
                    return false;
                }
            }

            return true;
        }

        [[nodiscard]] std::span<Label const> labels() const noexcept {
            if(_data == nullptr) {
                return {};
            }
            return _data->_labels;
        }

        [[nodiscard]] tl::optional<ServiceIdType> selectedServiceId() const noexcept {
            if(_data == nullptr) {
                return {};
            }
            return _data->_serviceId;
        }

        [[nodiscard]] std::string getDescription() const {
            std::string s{"Select"};
            if(auto const id = selectedServiceId(); id) {
                fmt::format_to(std::back_inserter(s), " serviceId {}", *id);
            }
            for(auto const &label : labels()) {
                fmt::format_to(std::back_inserter(s), " {}={}", label.key, label.value);
            }
            return s;
        }

    private:
        template <typename T>
        void addLabel(std::string_view key, T &&value) {
            using V = std::conditional_t<std::is_convertible_v<T, std::string_view>, std::string, std::remove_cvref_t<T>>;
            static_assert(std::is_copy_constructible_v<V>, "Select::where() needs a copyable value");

            Ichor::v1::any stored;
            if constexpr (fmt::is_formattable<V>::value) {
                stored = Ichor::v1::make_any<V>(std::forward<T>(value));
            } else {
                stored = Ichor::v1::make_unformattable_any<V>(std::forward<T>(value));
            }

            data()._labels.push_back(Label{
                .key = std::string{key},
                .value = std::move(stored),
                .typeHash = typeNameHash<V>(),
                .hash = [](Ichor::v1::any const &property) noexcept -> uint64_t {
                    return ankerl::unordered_dense::hash<V>{}(*Ichor::v1::any_cast<V const *>(&property));
                },
                .equals = [](Ichor::v1::any const &property, Ichor::v1::any const &wanted) noexcept -> bool {
                    auto const *p = Ichor::v1::any_cast<V const *>(&property);
                    return p != nullptr && *p == *Ichor::v1::any_cast<V const *>(&wanted);
                },
            });
        }

        struct Data final {
            std::vector<Label> _labels{};
            tl::optional<ServiceIdType> _serviceId{};
        };

        Data &data() {
            if(_data == nullptr) {
                _data = std::make_unique<Data>();
            }
            return *_data;
        }

        // Empty for most registrations: they only pay for a pointer
        std::unique_ptr<Data> _data{};
    };
}
