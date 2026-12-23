#include <ichor/DependencyManager.h>
#include <ichor/events/RunFunctionEvent.h>

void Ichor::DependencyManager::handleEvent(RunFunctionEventAsync &evt, ProcessEventContext &ctx) {
    INTERNAL_DEBUG("RunFunctionEventAsync {} {}", evt.id, evt.deadline.relative.count());

    // Do not handle stale run function events
    if(evt.originatingService != ServiceIdType{0}) {
        auto const requestingServiceIt = _services.find(evt.originatingService);
        if(requestingServiceIt == end(_services)) {
            INTERNAL_DEBUG("Service {} not found", evt.originatingService);
            return;
        }
        if(requestingServiceIt->second->getServiceState() == ServiceState::INSTALLED) {
            INTERNAL_DEBUG("Service {}:{} not active", evt.originatingService, requestingServiceIt->second->implementationName());
            return;
        }
        // Stopping waits until none of its coroutines are left, which never happens when a callback that takes longer than the interval of its
        // timer keeps being started. Not skipped otherwise: one of the other coroutines can be waiting for this.
        if(requestingServiceIt->second->getServiceState() == ServiceState::UNINJECTING && evt.run.previousIsSuspended()) {
            INTERNAL_DEBUG("Service {}:{} is stopping and the previous run isn't done", evt.originatingService, requestingServiceIt->second->implementationName());
            return;
        }
    }

    auto gen = evt.fun();
    gen.set_service_id(evt.originatingService);
    gen.set_deadline(evt.deadline);
    auto it = gen.begin();
    INTERNAL_DEBUG("state: {} {} {} {} {}", gen.done(), it.get_finished(), it.get_op_state(), it.get_promise_state(), it.get_promise_id());

    if (!it.get_finished()) {
        if constexpr (DO_INTERNAL_DEBUG) {
            ICHOR_ASSERT_ALWAYS(it.get_has_suspended(), "generator {} is not finished but did not suspend either", it.get_promise_id());
        }
        INTERNAL_DEBUG("contains2 {} {} {}", it.get_promise_id(), _scopedGenerators.contains(it.get_promise_id()),
                       _scopedGenerators.size() + 1);
        evt.run.setSuspended();
        auto &scoped = addScopedGenerator(it.get_promise_id(), ScopedGenerator{std::make_unique<AsyncGenerator<IchorBehaviour>>(std::move(gen)), std::move(ctx.uniqueEvt)});
        // auto scopedIt = _scopedEvents.emplace(it.get_promise_id(), std::move(ctx.uniqueEvt));
        ctx.evt = scoped.event.get();
    } else {
        if constexpr (DO_INTERNAL_DEBUG) {
            ICHOR_ASSERT_ALWAYS(!it.get_has_suspended(), "generator {} finished but has suspended", it.get_promise_id());
        }
    }
}
