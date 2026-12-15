#include <ichor/DependencyManager.h>

void Ichor::DependencyManager::handleEvent(ContinuableEvent &evt, ProcessEventContext &ctx) {
    INTERNAL_DEBUG("ContinuableEvent {} {} {}", evt.promiseId, evt.id, evt.priority);
    auto const genIt = _scopedGenerators.find(evt.promiseId);

    if (genIt == _scopedGenerators.end()) {
        return;
    }

    INTERNAL_DEBUG("ContinuableEvent2 {}", genIt->second.generator->done());

    bool finished{true};
    if (!genIt->second.generator->done()) {
        auto it = genIt->second.generator->begin_interface();
        INTERNAL_DEBUG("ContinuableEvent it {} {} {}", it->get_finished(), it->get_op_state(), it->get_promise_state());

        if (!it->get_finished() && it->get_promise_state() != state::value_not_ready_consumer_active) {
            if constexpr (DO_INTERNAL_DEBUG || DO_INTERNAL_COROUTINE_DEBUG) {
                ICHOR_ASSERT_ALWAYS(it->get_has_suspended(), "generator {} is not finished but did not suspend either", it->get_promise_id());
            }
        }

        finished = it->get_finished();
    }

    if (finished) {
        INTERNAL_DEBUG("removed {} size {}", evt.promiseId, _scopedGenerators.size() - 1);
        auto const id = genIt->second.generator->get_service_id();
        if(genIt->second.event.use_count() == 1) {
            handleEventCompletion(*genIt->second.event);
        }

        INTERNAL_DEBUG("removed {} checking pending stop for {}", evt.promiseId, id);
        // by promise id, the coroutines resumed above can change _scopedGenerators
        if(removeScopedGenerator(evt.promiseId, id)) {
            // A stop waits for all coroutines of the service, push it again only once the last one is done
            auto const pendingStopIt = _pendingStopsDueToCoroutine.find(id);
            if(pendingStopIt != _pendingStopsDueToCoroutine.end()) {
                INTERNAL_DEBUG("removed {} re-triggering StopServiceEvent for {}", evt.promiseId, id);

                // The original StopServiceEvent already marked a manual stop
                _eventQueue.pushPrioritisedEvent<StopServiceEvent>(pendingStopIt->second.originatingServiceId, std::min(INTERNAL_DEPENDENCY_EVENT_PRIORITY, pendingStopIt->second.priority), id, pendingStopIt->second.removeAfter, StopReason::AUTOMATIC);
                _pendingStopsDueToCoroutine.erase(pendingStopIt);
            }
        }
    }

    checkIfCanQuit(ctx.allEventInterceptorsCopy, ctx.eventInterceptorsCopy);
}
