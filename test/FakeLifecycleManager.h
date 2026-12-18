#pragma once

#include <ichor/dependency_management/LifecycleManager.h>

extern thread_local Ichor::unordered_set<ServiceIdType, ServiceIdHash> Ichor::v1::Detail::emptyDependencies;

class FakeLifecycleManager final : public ILifecycleManager {
public:
    ~FakeLifecycleManager() final = default;
    std::vector<Dependency *> interestedInDependencyGoingOffline(ILifecycleManager *dependentService) noexcept override {
        return {};
    }
    StartBehaviour dependencyOnline(v1::NeverNull<ILifecycleManager *> dependentService) override {
        return {};
    }
    AsyncGenerator<StartBehaviour> dependencyOffline(v1::NeverNull<ILifecycleManager *> dependentService, std::vector<Dependency *> const &deps) override {
        co_return {};
    }
    void finishDependencyOffline(v1::NeverNull<ILifecycleManager*> dependentService, std::vector<Dependency*> const &deps) override {
    }
    unordered_set<ServiceIdType, ServiceIdHash> &getDependencies() noexcept override {
        return Ichor::v1::Detail::emptyDependencies;
    }
    unordered_set<ServiceIdType, ServiceIdHash> &getDependees() noexcept override {
        return _serviceIdsOfDependees;
    }
    AsyncGenerator<StartBehaviour> startAfterDependencyOnline() override {
        co_return {};
    }
    AsyncGenerator<StartBehaviour> start() override {
        co_return {};
    }
    AsyncGenerator<StartBehaviour> stop() override {
        co_return {};
    }
    bool setInjected() override {
        return true;
    }
    bool setUninjected() override {
        return true;
    }
    [[nodiscard]] std::string_view implementationName() const noexcept override {
        return "FakeLifecycleManager";
    }
    [[nodiscard]] uint64_t type() const noexcept override {
        return 0;
    }
    [[nodiscard]] ServiceIdType serviceId() const noexcept override {
        return ServiceIdType{0};
    }
    [[nodiscard]] uint64_t getPriority() const noexcept override {
        return 0;
    }
    [[nodiscard]] ServiceState getServiceState() const noexcept override {
        return {};
    }
    v1::NeverNull<IService *> getIService() noexcept override {
        std::terminate();
    }
    [[nodiscard]] v1::NeverNull<IService const *> getIService() const noexcept override {
        std::terminate();
    }
    [[nodiscard]] std::span<Dependency const> getInterfaces() const noexcept override {
        return {};
    }
    [[nodiscard]] Properties const &getProperties() const noexcept override {
        return _properties;
    }
    [[nodiscard]] DependencyRegister const *getDependencyRegistry() const noexcept override {
        return _dependencyRegistry;
    }
    [[nodiscard]] bool isInternalManager() const noexcept final {
        return false;
    }
    void insertSelfInto(uint64_t keyOfInterfaceToInject, ServiceIdType serviceIdOfOther, std::function<void(v1::NeverNull<void *>, IService &)> &) override {

    }
    void removeSelfInto(uint64_t keyOfInterfaceToInject, ServiceIdType serviceIdOfOther, std::function<void(v1::NeverNull<void *>, IService &)> &) override {

    }

    void setMeta(ServiceMeta &&meta) {
        _meta = std::move(meta);
    }

    unordered_set<ServiceIdType, ServiceIdHash> _serviceIdsOfDependees; // services that depend on this service
    Properties _properties;
    DependencyRegister *_dependencyRegistry{};
};
