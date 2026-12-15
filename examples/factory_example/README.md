# Factory Example

This example shows how to create services on request, with a factory (`DependencyManager::registerFactory()`).

When a service is created normally, that dependency is considered a globally available dependency. That is, every service requesting it, will get a handle to the very same dependency. Sometimes a service needs its own instance instead: loggers with their own log level, a connection, or here, a service per "scope".

The factory only says how to create one: `createFor()`, and optionally `factoryKey()` to share one between requests with the same key. Ichor offers what it creates only to the services it was created for, and stops and removes it when the last of them is removed, or when the factory stops.

This demonstrates the following concepts:
* Fulfilling a dependency per request, or per key such as a scope, instead of globally
* How to use `registerFactory()` to create a per-request dependency
