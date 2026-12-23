#include <ichor/DependencyManager.h>

void Ichor::DependencyManager::handleEvent(ContinuableEvent &evt, ProcessEventContext &ctx) {
    INTERNAL_DEBUG("ContinuableEvent {} {} {}", evt.promiseId, evt.id, evt.deadline.relative.count());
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
            // Stopping and removing a service waits for all its coroutines
            if(auto const svcIt = _services.find(id); svcIt != _services.end()) {
                auto &svc = *svcIt->second;
                if(svc.getServiceState() == ServiceState::UNINJECTING || (svc.getServiceState() == ServiceState::INSTALLED && svc._lifecycle.desired == v1::Detail::DesiredState::REMOVED)) {
                    markDirty(svc);
                }
            }
        }
    }

    checkIfCanQuit();
}
