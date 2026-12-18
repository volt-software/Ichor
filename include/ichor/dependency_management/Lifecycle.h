#pragma once

#include <ichor/CoreTypes.h>
#include <ichor/Enums.h>
#include <cstdint>
#include <limits>
#include <vector>

// How the DependencyManager decides what has to happen to a service: it compares what a service should be with what it is, instead of reacting
// to each change by itself. See docs/10-ServiceLifecycle.md.

namespace Ichor::v1::Detail {
    /// What a service should be
    enum class DesiredState : uint8_t {
        RUNNING, // whenever its required dependencies are there
        STOPPED, // until a StartServiceEvent
        REMOVED // stopped and then removed, this is final
    };

    /// The start() or stop() of a service that is suspended. A service has at most one.
    enum class LifecycleTransition : uint8_t {
        NONE,
        STARTING,
        STOPPING
    };

    /// Which providers a service has to look for itself. Otherwise those that become ACTIVE offer themselves.
    enum class ProviderSearch : uint8_t {
        NONE,
        MISSING, // for dependencies that take one and don't have any: it lost one
        ALL // it was just inserted, or missed some while it was stopping
    };

    enum class LifecycleAction : uint8_t {
        NONE,
        START, // INSTALLED -> STARTING -> INJECTING, or INSTALLED again if it fails
        ACTIVATE, // INJECTING -> ACTIVE, and inject it into the services requesting it
        UNINJECT, // INJECTING/ACTIVE -> UNINJECTING, and let the services using it give it back
        STOP, // UNINJECTING -> STOPPING -> INSTALLED
        REMOVE
    };

    struct LifecycleInputs final {
        ServiceState state{ServiceState::INSTALLED};
        DesiredState desired{DesiredState::RUNNING};
        bool busy{}; // in a LifecycleTransition
        bool satisfied{true}; // all required dependencies have a provider
        bool losesRequiredProvider{}; // the last provider of a required dependency wants to stop
        bool startFailed{}; // and nothing changed since
        bool inUse{}; // injected into other services, or running coroutines of its own
        bool quitting{};
    };

    /// The next step to get a service from what it is to what it should be. NONE: it is there, or something else has to happen first.
    [[nodiscard]] constexpr LifecycleAction nextLifecycleAction(LifecycleInputs const &in) noexcept {
        if(in.busy) {
            return LifecycleAction::NONE;
        }

        bool const hasToStop = in.desired != DesiredState::RUNNING || in.losesRequiredProvider;

        switch(in.state) {
            case ServiceState::INSTALLED:
                if(in.desired == DesiredState::REMOVED) {
                    return in.inUse ? LifecycleAction::NONE : LifecycleAction::REMOVE;
                }
                return !hasToStop && in.satisfied && !in.startFailed && !in.quitting ? LifecycleAction::START : LifecycleAction::NONE;
            case ServiceState::INJECTING:
                return hasToStop || in.quitting ? LifecycleAction::UNINJECT : LifecycleAction::ACTIVATE;
            case ServiceState::ACTIVE:
                return hasToStop ? LifecycleAction::UNINJECT : LifecycleAction::NONE;
            case ServiceState::UNINJECTING:
                return in.inUse ? LifecycleAction::NONE : LifecycleAction::STOP;
            case ServiceState::UNINSTALLED:
            case ServiceState::STARTING:
            case ServiceState::STOPPING:
                return LifecycleAction::NONE;
        }
        return LifecycleAction::NONE;
    }

    /// What the DependencyManager keeps per service to do so
    struct LifecycleRecord final {
        static constexpr uint64_t NOT_DIRTY = std::numeric_limits<uint64_t>::max();

        std::vector<ServiceIdType> leaving{}; // its providers that want to stop, until it has given them back
        uint64_t dirtyPriority{NOT_DIRTY}; // last priority it was queued for reconciling with and that wasn't handled yet
        DesiredState desired{DesiredState::RUNNING};
        LifecycleTransition transition{LifecycleTransition::NONE};
        ProviderSearch search{ProviderSearch::NONE};
        bool startFailed{};
        bool stopRequested{}; // it was told that it has to stop
    };
}
