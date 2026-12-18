#pragma once

#include <string_view>
#include <span>
#include <ichor/Common.h>
#include <ichor/coroutines/Task.h>
#include "Dependency.h"
#include "DependencyRegister.h"
#include "ServiceMeta.h"
#include "Lifecycle.h"
#include <ichor/Concepts.h>

namespace Ichor {
    class DependencyManager;

    namespace v1::Detail {
        /// Gives service the Config in config. Returns false if it doesn't take one at run time, or if config holds something else.
        template <typename ServiceType>
        [[nodiscard]] bool updateServiceConfig([[maybe_unused]] ServiceType &service, [[maybe_unused]] Ichor::v1::any &&config) {
            if constexpr (TakesConfigAtRunTime<ServiceType>) {
                auto *value = Ichor::v1::any_cast<typename ServiceType::Config *>(&config);
                if(value == nullptr) {
                    return false;
                }
                service.onConfigChanged(std::move(*value));
                return true;
            } else {
                return false;
            }
        }
    }

    /// Type erasure abstract class.
    class ILifecycleManager {
    public:
        virtual ~ILifecycleManager() = default;
        /// Injects provider into the dependencies of this service that take it and don't have it yet.
        /// \return whether a dependency without a provider got one
        virtual bool takeProvider(v1::NeverNull<ILifecycleManager*> provider) = 0;
        /// Whether a required dependency would be without a provider if this service gave provider back
        [[nodiscard]] virtual bool needsProvider(ILifecycleManager &provider) noexcept = 0;
        /// Removes provider from the dependencies it was injected into by takeProvider()
        virtual void releaseProvider(v1::NeverNull<ILifecycleManager*> provider) = 0;
        [[nodiscard]] virtual unordered_set<ServiceIdType, ServiceIdHash> &getDependencies() noexcept = 0;
        [[nodiscard]] virtual unordered_set<ServiceIdType, ServiceIdHash> &getDependees() noexcept = 0;
        [[nodiscard]] virtual AsyncGenerator<StartBehaviour> start() = 0;
        [[nodiscard]] virtual AsyncGenerator<StartBehaviour> stop() = 0;
        [[nodiscard]] virtual bool setInjected() = 0;
        [[nodiscard]] virtual bool setUninjected() = 0;
        /// Tells the service that it has to stop, see AdvancedService::onStopRequested()
        virtual void requestStop() = 0;
        [[nodiscard]] ICHOR_PURE_FUNC_ATTR virtual std::string_view implementationName() const noexcept = 0;
        [[nodiscard]] ICHOR_PURE_FUNC_ATTR virtual uint64_t type() const noexcept = 0;
        [[nodiscard]] ICHOR_PURE_FUNC_ATTR virtual ServiceIdType serviceId() const noexcept = 0;
        [[nodiscard]] virtual uint64_t getPriority() const noexcept = 0;
        [[nodiscard]] virtual ServiceState getServiceState() const noexcept = 0;
        [[nodiscard]] virtual v1::NeverNull<IService*> getIService() noexcept = 0;
        [[nodiscard]] virtual v1::NeverNull<IService const*> getIService() const noexcept = 0;
        [[nodiscard]] virtual std::span<Dependency const> getInterfaces() const noexcept = 0;
        [[nodiscard]] virtual Properties const & getProperties() const noexcept = 0;
        [[nodiscard]] virtual DependencyRegister const * getDependencyRegistry() const noexcept = 0;
        [[nodiscard]] virtual bool isInternalManager() const noexcept = 0;
        virtual void insertSelfInto(uint64_t keyOfInterfaceToInject, ServiceIdType serviceIdOfOther, std::function<void(v1::NeverNull<void*>, IService&)>&) = 0;
        virtual void removeSelfInto(uint64_t keyOfInterfaceToInject, ServiceIdType serviceIdOfOther, std::function<void(v1::NeverNull<void*>, IService&)>&) = 0;

        /// The labels and filter of the service
        [[nodiscard]] ServiceMeta const & getMeta() const noexcept {
            return _meta;
        }

        /// Adds changes to the properties of the service, replacing those with the same keys, and tells the service.
        /// \return false if it has none
        virtual bool updateProperties([[maybe_unused]] Properties &&changes) {
            return false;
        }
        /// Gives the service a new Config.
        /// \return false if it doesn't take one at run time, or if config isn't its Config
        virtual bool updateConfig([[maybe_unused]] Ichor::v1::any &&config) {
            return false;
        }

    protected:
        friend DependencyManager; // sets _meta when creating the service

        ServiceMeta _meta{};
        v1::Detail::LifecycleRecord _lifecycle{};
    };
}
