#pragma once

#include <ichor/CoreTypes.h>
#include <ichor/dependency_management/ILifecycleManager.h>
#include <ichor/dependency_management/TemplatedFilter.h>
#include <tl/optional.h>
#include <ichor/Common.h>
#include <ichor/stl/ReferenceCountedPointer.h>
#include <concepts>
#include <string>

namespace Ichor {

    /// Matches services with a label (see ServiceMeta) key that equals val
    template <typename T, bool MissingOk>
    class LabelFilterEntry final {
    public:
        LabelFilterEntry(std::string_view _key, T _val) noexcept : key(_key), val(std::move(_val)) {}

        [[nodiscard]] bool matches(ILifecycleManager const &manager) const noexcept {
            auto const &labels = manager.getMeta().labels();
            auto const propVal = labels.find(key);

            if(propVal == cend(labels)) {
                return MissingOk;
            }

            auto const *typedVal = Ichor::v1::any_cast<T const *>(&propVal->second);

            if(typedVal == nullptr) {
                return MissingOk;
            }

            return *typedVal == val;
        }

        [[nodiscard]] std::string getDescription() const noexcept {
            std::string s;
            fmt::format_to(std::back_inserter(s), "LabelFilterEntry {}:{}", key, val);
            return s;
        }

        std::string_view key;
        T val;
    };

    /// Matches services that requested DepT with a property key that equals val
    template <typename DepT, typename PropT, bool MissingOk>
    class DependencyPropertiesFilterEntry final {
    public:
        DependencyPropertiesFilterEntry(std::string_view _key, PropT _val) noexcept : key(_key), val(std::move(_val)) {}

        [[nodiscard]] bool matches(ILifecycleManager const &manager) const noexcept {
            auto registry = manager.getDependencyRegistry();

            if(registry == nullptr) {
                return MissingOk;
            }

            auto it = registry->find(typeNameHash<DepT>());

            if(it == registry->end()) {
                return MissingOk;
            }

            auto const &props = std::get<tl::optional<Properties>>(it->second);

            if(!props) {
                return MissingOk;
            }

            auto const propVal = (*props).find(key);

            if(propVal == cend(*props)) {
                return MissingOk;
            }

            auto const *typedVal = Ichor::v1::any_cast<PropT const *>(&propVal->second);

            if(typedVal == nullptr) {
                return MissingOk;
            }

            return *typedVal == val;
        }

        [[nodiscard]] std::string getDescription() const noexcept {
            std::string s;
            fmt::format_to(std::back_inserter(s), "DependencyPropertiesFilterEntry {}:{}:{}", typeName<DepT>, key, val);
            return s;
        }

        std::string_view key;
        PropT val;
    };

    class ServiceIdFilterEntry final {
    public:
        explicit ServiceIdFilterEntry(ServiceIdType _id) noexcept : id(_id) {}

        [[nodiscard]] bool matches(ILifecycleManager const &manager) const noexcept {
            return manager.serviceId() == id;
        }

        [[nodiscard]] tl::optional<ServiceIdType> onlyMatchingServiceId() const noexcept {
            return id;
        }

        [[nodiscard]] std::string getDescription() const noexcept {
            std::string s;
            fmt::format_to(std::back_inserter(s), "ServiceIdFilterEntry {}", id);
            return s;
        }

        ServiceIdType id;
    };
}
