#pragma once

#include <ichor/Common.h>
#include <ichor/CoreTypes.h>
#include <ichor/ConstevalHash.h>
#include <ichor/dependency_management/ServiceMeta.h>
#include <tl/optional.h>
#include <fmt/format.h>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace Ichor {
    /// Which providers a service wants for a dependency, given to DependencyRegister::registerDependency(): equality on the labels of
    /// providers (see ServiceMeta), or one provider by id. An empty one (the default) takes any provider. The provider's own Filter, if it has one, has to match
    /// as well.
    ///
    ///     reg.registerDependency<IStorage>(this, DependencyFlags::REQUIRED, Select::where("region", "eu").andWhere("replica", false));
    ///
    /// The DependencyManager indexes them: a service with a Select doesn't get offered all providers of the interface.
    class Select final {
    public:
        /// A condition on one label of a provider
        struct Label final {
            std::string key;
            Ichor::v1::any value;
            /// typeNameHash of the type of value: a provider's label of another type doesn't match
            uint64_t typeHash;
            /// Hash of a label holding that type, for the DependencyManager's index
            uint64_t (*hash)(Ichor::v1::any const &) noexcept;
            /// Whether a label holding that type equals value
            bool (*equals)(Ichor::v1::any const &label, Ichor::v1::any const &value) noexcept;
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

        /// Providers whose label key holds a value of the same type, equal to value. String literals and std::string_views are compared as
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

        /// Whether a provider with this id and these labels is selected
        [[nodiscard]] bool matches(ServiceIdType providerId, Properties const &providerLabels) const noexcept {
            if(_data == nullptr) {
                return true;
            }
            if(_data->_serviceId && *_data->_serviceId != providerId) {
                return false;
            }

            for(auto const &label : _data->_labels) {
                auto const provided = providerLabels.find(label.key);
                if(provided == providerLabels.end() || provided->second.type_hash() != label.typeHash || !label.equals(provided->second, label.value)) {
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
            using V = v1::Detail::LabelValue<T>;

            data()._labels.push_back(Label{
                .key = std::string{key},
                .value = v1::Detail::makeLabelValue(std::forward<T>(value)),
                .typeHash = typeNameHash<V>(),
                .hash = [](Ichor::v1::any const &provided) noexcept -> uint64_t {
                    return ankerl::unordered_dense::hash<V>{}(*Ichor::v1::any_cast<V const *>(&provided));
                },
                .equals = [](Ichor::v1::any const &provided, Ichor::v1::any const &wanted) noexcept -> bool {
                    auto const *p = Ichor::v1::any_cast<V const *>(&provided);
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
