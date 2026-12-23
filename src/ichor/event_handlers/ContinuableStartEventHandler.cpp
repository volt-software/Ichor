#include <ichor/DependencyManager.h>

void Ichor::DependencyManager::handleEvent(ContinuableStartEvent &evt, ProcessEventContext &ctx) {
    INTERNAL_DEBUG("ContinuableStartEvent {} {} {}", evt.promiseId, evt.id, evt.deadline.relative.count());
    auto const genIt = _scopedGenerators.find(evt.promiseId);

    if (genIt == _scopedGenerators.end()) {
        return;
    }

    INTERNAL_DEBUG("ContinuableStartEvent {}", genIt->second.generator->done());

    if(!genIt->second.generator->done()) {
        auto it = genIt->second.generator->begin_interface();
        INTERNAL_DEBUG("ContinuableStartEvent it {} {} {}", it->get_finished(), it->get_op_state(), it->get_promise_state());

        if(!it->get_finished()) {
            if constexpr (DO_INTERNAL_DEBUG || DO_INTERNAL_COROUTINE_DEBUG) {
                ICHOR_ASSERT_ALWAYS(it->get_has_suspended(), "generator {} is not finished but did not suspend either", it->get_promise_id());
            }
            return;
        }
    }

    // Only start() and stop() of services give a StartBehaviour, see startService() and stopService()
    if(auto const type = genIt->second.event->get_type(); type != StartServiceEvent::TYPE && type != StopServiceEvent::TYPE) {
        ICHOR_EMERGENCY_LOG2(_logger, "{}", genIt->second.event->get_name());
        ICHOR_EMERGENCY_LOG1(_logger, "Something went wrong, perhaps your coroutine uses the internal StartBehaviour as a return type. Otherwise, please file a bug in Ichor.");
        std::terminate();
    }

    auto const svcId = genIt->second.generator->get_service_id();
    removeScopedGenerator(evt.promiseId, svcId);
    finishTransition(svcId);
    checkIfCanQuit();
}
