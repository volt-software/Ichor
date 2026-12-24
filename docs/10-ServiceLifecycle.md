# Service Lifecycle

How Ichor starts, stops and removes services.

## What a service is, and what it should be

Ichor keeps two things per service: the state it is in, and what it should be.

| It should be | Because |
|---|---|
| running | The default, or a StartServiceEvent. It runs whenever its required dependencies have a provider. |
| stopped | A StopServiceEvent. It stays stopped until a StartServiceEvent, also when its dependencies come and go. |
| removed | A StopServiceEvent with `removeAfter`, the last service a factory created it for is gone, or the program is quitting. This is final. |

Whenever something changes for a service, Ichor *reconciles* it: it compares the two and takes the next steps to get from one to the other. What caused the change doesn't matter, only what is true now.

```mermaid
stateDiagram-v2
    INSTALLED --> STARTING: should run, required dependencies have a provider
    STARTING --> INJECTING: start() succeeded
    STARTING --> INSTALLED: start() failed
    INJECTING --> ACTIVE: injected into the services requesting it
    INJECTING --> UNINJECTING: has to stop already
    ACTIVE --> UNINJECTING: has to stop
    UNINJECTING --> STOPPING: no service uses it, its own coroutines are done
    STOPPING --> INSTALLED: stop() is done
    INSTALLED --> [*]: should be removed
```

A service *has to stop* when it should be stopped or removed, or when the last provider of one of its required dependencies has to stop. So stopping a service stops everything that requires it first, all the way up, and they are started again when it comes back.

The decision is one function, `nextLifecycleAction()` in `include/ichor/dependency_management/Lifecycle.h`, the steps are in `src/ichor/dependency_management/Reconciler.cpp`.

## Giving back a provider

When a provider has to stop, every service using it gives it back (`removeDependencyInstance()`) as soon as it can:

- if the dependency isn't `REQUIRED`, or has another provider: right away, the service keeps running;
- otherwise once the service has stopped. Its `stop()` can still use the provider.

After that, a dependency that takes one provider gets another active one if there is any, the one with the highest `ServiceMeta::rank()` first. The old one is always removed before the new one is added.

## start() and stop()

Both are coroutines. While one is suspended nothing else happens to that service, whatever changes is dealt with afterwards. For example, starting a service that is stopping starts it again when it has stopped.

- If `start()` returns an error, the service stays INSTALLED. Ichor calls it again after a StartServiceEvent, or when a dependency that had no provider gets one.
- `stop()` is called once no service uses this one anymore and all its own coroutines (event handlers, timer callbacks, RunFunctionEventAsyncs it pushed) have finished.

That last one means that a coroutine waiting for something that only happens in `stop()` waits forever. Override `onStopRequested()` for those: it is called once when the service has to stop, before waiting for anything, also when `start()` is suspended. `isStopRequested()` tells the same from then on:

```c++
void onStopRequested() final {
    _received.set(); // end what our coroutines wait for
}

AsyncGenerator<IchorBehaviour> handleEvent(MyEvent const &) {
    co_await _received;
    if(isStopRequested()) {
        co_return {};
    }
    // ...
}
```

## Waiting for a service

```c++
tl::expected<void, WaitError> started = co_await dm.waitForServiceStarted(svcId);
tl::expected<void, WaitError> stopped = co_await dm.waitForServiceStopped(svcId);
```

They return an error if it won't happen: its `start()` failed (`START_FAILED`), it was removed (`SERVICE_REMOVED`) or the program is quitting (`QUITTING`). `co_await pushEventAsync<StopServiceEvent>(...)` only waits until the event was handled, the service can still be stopping then.

## Quitting

A QuitEvent makes every service one that should be removed. Services with a later deadline are asked once all services with an earlier one have stopped, unless something they require stops earlier. With such a deadline a logger can stay around for services that don't depend on it. Deadlines up to INTERNAL_DEPENDENCY_DEADLINE count as the same. Nothing is started anymore. The event loop ends when all services have stopped and all coroutines have finished.

Because of that order, a `stop()` shouldn't wait for something that a service with a later deadline only does when it stops: that service hasn't been asked to stop yet. To not wait forever, the services with the next deadline are asked anyway when no service has stopped for a second, and the framework logger gets a warning with the services that are still stopping. This is the same for all queues. It means that:

* Every such wait makes quitting take at least a second longer. Give both services the same deadline, or let the later one require the one that waits, which makes it stop first.
* The order isn't guaranteed for a service that takes longer than a second to stop.
* Waiting in `stop()` for a service that it requires to stop never ends, as that one waits until it isn't used anymore.

A service can use what it requires until it has stopped, its timers included: they keep expiring and it can still create new ones, also in `stop()`. Quitting therefore takes as long as the longest wait of a coroutine. End a long one in `onStopRequested()`, and give waits for something outside of the program a timeout: a server that never answers otherwise keeps it from quitting. With the exception of ctrl+c: a queue that captures it gives up after its quit timeout, 5 seconds by default, and then destroys services that are still stopping and coroutines that are still waiting.

If the callback given to `setCallbackAsync()` takes longer than the interval of its timer, its runs overlap. Once the service has to stop, a run is skipped when the previous one isn't done yet, as there would otherwise always be a coroutine left to wait for.

## Order and deadlines

Services that need reconciling are queued by deadline, a ReconcileEvent with that deadline handles them: that of the service, or INTERNAL_DEPENDENCY_DEADLINE if that is earlier. Services with the same deadline are handled in the order in which something changed for them. Stopping what uses a service happens with the deadline of what stopped it. A ReconcileEvent handles at most 64 services before it lets more urgent events go first.

Interceptors can see ReconcileEvents, but like for other internal events, not prevent them.
