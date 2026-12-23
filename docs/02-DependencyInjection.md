#include <ichor/ScopedServiceProxy.h>
# Dependency Injection (DI)

Ichor heavily uses Dependency Injection to ensure easier long term maintainability as well as make it easier to modify Ichor to suit the users use-cases.

## What is DI?

DI is a design pattern that decouples the creation of objects from using them. Instead of knowing about objects/functions directly, they are 'hidden' behind a virtual interface and the code using the interface doesn't know anything about its internals.

The benefits of this pattern are generally:

* Refactoring costs go down in big projects
* Better seperation of concerns, i.e. easier to reason about code
* Easier to test parts of the code in isolation

Obviously, the cost is a bit of boilerplate.

There's a lot of resources on DI in C++ already, please consult the Extra Resources at the bottom of the page to get a more detailled explanation of this pattern.

## Why use DI in C++?

C++ users traditionally are looking to get as close to the metal as possible. Even going so far as to look down upon using virtual method calls, as that introduces vtable lookups, pointer indirection and prevents inlining. 

However, as compilers have been getting better (e.g. [LTO](https://en.wikipedia.org/wiki/Interprocedural_optimization)), processors get better at branch prediction and have more L1/L2/L3 cache, the impact of virtual methods have been reduced. Moreover, software developers don't need the maximum performance everywhere, just in hot code paths or there where the profiler shows a lot of CPU time.

Everywhere else, developers should prefer increasing development productivity and code quality. DI is a pattern that helps achieve those goals.

## How is DI implemented in Ichor?

Ichor provides two methods of using DI:

### Constructor Injection

Ichor contains some template deductions to figure out what interfaces the code requests from a constructor. This is the simplest form of using DI, but doesn't allow you to specify if the dependency is required/optional nor does it support multiple instances of the same type.

e.g. here is a service that adds a REST API endpoint to the running HTTP host service:

```c++
class BasicService final {
public:
    BasicService(IHttpHostService *hostService) {
        _routeRegistration = hostService->addRoute(HttpMethod::get, "/basic", [this, serializer](HttpRequest &req) -> Task<HttpResponse> {
            std::string_view body_view = "<html><body>This is my basic webpage</body></html>";
            std::vector<uint8_t> body{body_view.begin(), body_view.end()};
            co_return HttpResponse{HttpStatus::ok, "text/plain", std::move(body), {}};
        });
    }

private:
    HttpRouteRegistration _routeRegistration{};
};
```

Of course, Ichor needs to know about this type and this is done by registering it during initialization:

```c++
auto queue = std::make_unique<PriorityQueue>(spinlock);
auto &dm = queue->getManager();
dm.createServiceManager<ChronoClock, IClock>(); // HttpHostService gets the time from an IClock
dm.createServiceManager<HttpHostService, IHttpHostService>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1")}, {"Port", Ichor::v1::make_any<uint16_t>(static_cast<uint16_t>(80))}});
dm.createServiceManager<BasicService>();
queue->start(CaptureSigInt);
```

As soon as `HttpHostService` is initialized, Ichor notices that all requested dependencies of `BasicService` have been met and constructs it.

### Runtime Injection

The second option Ichor provides is to requests dependencies through a special constructor and allow the programmer to respond to a dependency becoming available or going away. This is especially useful when a piece of code is interested in multiple instances of the same type or if the dependency is optional. The [optional dependency example](../examples/optional_dependency_example) is a good show case of this.

The code generally follows this pattern:

```c++
// AdvancedService takes the deriving class as its template argument, only that class can construct it
class MyService final : public AdvancedService<MyService> {
public:
    // Creating instances of a service includes properties, and these need to be stored in the parent class. Be careful to move them each time and don't use the props variable but instead call getProperties(), if you need them.
    MyService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
        reg.registerDependency<ILogger>(this, DependencyFlags::REQUIRED); // Request ILogger as a required dependency (the start function will only be called if all required dependencies have at least 1 instance available)
        reg.registerDependency<IOptionalService>(this, DependencyFlags::NONE); // Request IOptionalService as an optional dependency. This does not influence the start and stop functions.
    }
    ~MyService() final = default;

private:
    Task<tl::expected<void, Ichor::StartError>> start() final {
        // this function is called when all required dependencies have been met with at least 1 instance
        co_return {};
    }

    Task<void> stop() final {
        // this function is called when the MyService instance is in a started state but one or more of the required dependencies are not available anymore. This function is guaranteed to be called before the removeDependencyInstance function is called for the dependency that is going away.
        co_return;
    }

    void addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*>, IService &) {
        // This function has this exact signature (so non-const reference parameters) and is called every time an ILogger instance is succesfully started.
    }

    void removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*>, IService&) {
        // This function has this exact signature (so non-const reference parameters) and is called every time an ILogger instance is stopping.
    }

    void addDependencyInstance(Ichor::ScopedServiceProxy<IOptionalService*>, IService &isvc) {
        // This function has this exact signature (so non-const reference parameters) and is called every time an IOptionalService instance is succesfully started.
    }

    void removeDependencyInstance(Ichor::ScopedServiceProxy<IOptionalService*>, IService&) {
        // This function has this exact signature (so non-const reference parameters) and is called every time an IOptionalService instance is stopping.
    }

    // The dependency register needs to access the private functions to inject the dependencies
    // If you prefer, you can make the 6 functions above all public and then this won't be necessary. That's purely a stylistic choice, as the interface that other objects use won't have these functions mentioned at all.
    friend DependencyRegister;
};
```

## Configuration

There are two kinds of information about a service:

- Its **settings**, for the service itself: a log level, an address, a timeout. Ichor doesn't look at them, and they can be changed while the service runs.
- Its **metadata**, for Ichor: the labels other services select it by, and a filter for which services it is offered to. It is given when the service is created and can't change afterwards, because Ichor indexes it. See [Choosing providers](#choosing-providers).

### Settings

Properties are a map from names to `Ichor::v1::any`. Read them with the functions in `ichor/PropertyAccess.h` instead of `operator[]`, which would insert an empty value for a missing one:

```c++
auto const &address = Ichor::v1::getProperty<std::string>(getProperties(), "Address"); // terminates, naming the property, if it's missing or not a std::string
auto const *port = Ichor::v1::findProperty<uint16_t>(getProperties(), "Port"); // nullptr if it's missing or not a uint16_t
auto const debug = Ichor::v1::getPropertyOr<bool>(getProperties(), "Debug", false);
```

A service can also take typed configuration: it declares a `Config` type and takes one in its constructor, after the properties. The compiler then checks the names and types of the settings:

```c++
struct MyConfig final {
    std::string address{"127.0.0.1"};
    uint16_t port{8080};
};

class MyService final : public AdvancedService<MyService> {
public:
    using Config = MyConfig;

    MyService(DependencyRegister &reg, Properties props, Config config) : AdvancedService(std::move(props)), _config(std::move(config)) {
        reg.registerDependency<ILogger>(this, DependencyFlags::REQUIRED);
    }
    // ...
private:
    Config _config;
};

dm.createServiceManager<MyService>(MyConfig{.port = 9000});
// Properties, metadata and a priority can still be given after the config
dm.createServiceManager<MyService>(MyConfig{.port = 9000}, Properties{}, ServiceMeta{}.label("region", "eu"), INTERNAL_EVENT_PRIORITY);
```

Without dependencies the constructor is `MyService(Properties props, Config config)`. A service can have both constructors, with the properties one turning the properties into a `Config`: the `EventStatisticsService` does that.

### Changing settings at run time

```c++
// Can be called from any thread, the service gets them on its own event loop
dm.updateProperties(loggerId, Properties{{"LogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_DEBUG)}});
dm.updateConfig<MyService>(myServiceId, MyConfig{.port = 9001});
```

`updateProperties()` adds the given properties, replacing those with the same names, and then calls `onPropertiesChanged()` with the changes. Override it to act on them:

```c++
void onPropertiesChanged(Properties const &changed) final {
    _level = Ichor::v1::getPropertyOr<LogLevel>(changed, "LogLevel", _level);
}
```

`updateConfig()` calls `void onConfigChanged(Config config)`, which has to be a public function of the service. A service without it doesn't compile with `updateConfig()`.

Both happen whatever the state of the service is. If it isn't running yet, its `start()` sees the new settings. If its `start()` or `stop()` is waiting for something, the change arrives in between. Don't keep references to the values of properties: an update replaces them.

## Multiple Requests Of Same Type

There are two ways to request dependencies of the same type. Note that this requires using the AdvancedService method of requestion dependencies.

The easiest is to specify the `ALLOW_MULTIPLE` flag for the dependency:

```c++
MyService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
    reg.registerDependency<ISomeService>(this, DependencyFlags::ALLOW_MULTIPLE); // optional dependency
    reg.registerDependency<ISomeService>(this, DependencyFlags::REQUIRED | DependencyFlags::ALLOW_MULTIPLE); // required dependency
}
```

This can also be combined with the `REQUIRED` flag, although as soon as one service is injected of the request type, it is considered satisfied and may start the service. Similarly, the service is only stopped once all services of the requested type are removed.

The second way is to duplicate the request for the number of times you want:

```c++
MyService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
    // MyService now needs exactly 3 services before it starts.
    reg.registerDependency<ISomeService>(this, DependencyFlags::REQUIRE);
    reg.registerDependency<ISomeService>(this, DependencyFlags::REQUIRE);
    reg.registerDependency<ISomeService>(this, DependencyFlags::REQUIRE);
}
```

## Declaring dependencies as a type

Instead of registering its dependencies in its constructor, a service can declare them as a type. Ichor registers them, and they are known at compile time:

```c++
class MyService final : public AdvancedService<MyService> {
public:
    using Dependencies = Ichor::Dependencies<Required<ILogger>, Optional<IClock>, Many<IPlugin>>;

    explicit MyService(Properties props) : AdvancedService(std::move(props)) {}
    // addDependencyInstance() and removeDependencyInstance() for each of them, as with registerDependency()
};
```

`Required` and `Optional` take one provider, `Many` takes all there are and `AtLeastOne` is a required `Many`. A dependency with a `Select` or properties, or one that depends on the configuration, still has to be registered: the constructor can take a `DependencyRegister &` as well. List those that are always registered in `using RegisteredDependencies = Ichor::Dependencies<...>;`, and what a factory creates in `using Creates = Ichor::Creates<...>;`, for what follows.

With the services of a program as a type, the compiler can check that each of them has what it requires:

```c++
#include <ichor/dependency_management/ServiceGraph.h>

using Services = Ichor::ServiceGraph<
    ServiceNode<CoutFrameworkLogger, IFrameworkLogger>, // as in createServiceManager<CoutFrameworkLogger, IFrameworkLogger>()
    ServiceNode<LoggerFactory<CoutLogger>, ILoggerFactory>,
    ServiceNode<MyService>>;
static_assert(Services::check()); // doesn't compile if a required dependency is missing, or if services require each other
```

The error names the service and the interface. `Services::toMermaid()` returns a diagram of them. Services with constructor injection can be in there too, their dependencies are the parameters of their constructor. What only happens at run time isn't checked, such as a `Select` that nothing matches: use `getMissingDependencies()` for that.

## Choosing providers

By default a dependency takes any provider of its interface (the first one, or all of them with `ALLOW_MULTIPLE`). A `Select` makes the requesting service choose, by the labels of the providers or by id:

```c++
dm.createServiceManager<Storage, IStorage>(Properties{}, ServiceMeta{}.label("region", "eu").label("replica", false));
MyService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
    // Only storage with region "eu" that isn't a replica. The values have to have the same type as the labels: "eu" is stored and compared as a std::string.
    reg.registerDependency<IStorage>(this, DependencyFlags::REQUIRED, Select::where("region", "eu").andWhere("replica", false));
    // Properties for factories and trackers, and a Select
    reg.registerDependency<IHostService>(this, DependencyFlags::REQUIRED, Properties{}, Select::serviceId(hostId));
}
```

Ichor indexes these, so a service with a `Select` isn't offered every provider of the interface. When a service registers an interface more than once, a provider goes to a registration that selects it before one without a `Select`. A provider can also choose its requesters, with a filter. If it has one, that has to match as well:

```c++
dm.createServiceManager<Storage, IStorage>(Properties{}, ServiceMeta{}.filter(ServiceIdFilterEntry{requesterId}));
```

`ichor/Filter.h` has entries that match a service by id, by a label, or by the properties it requested a dependency with. Any type with `matches(ILifecycleManager const &)` and `getDescription()` works too. Filters other than by id are called for every service requesting the interface, so prefer a `Select` when the requester can choose.

When a provider goes away, a dependency that takes one provider gets another active one, if there is any. A service requiring it is stopped, loses the old provider, gets the new one and is started again (unless it was stopped manually). For a dependency that isn't `REQUIRED` the provider is replaced while the service keeps running. In both cases `removeDependencyInstance()` with the old provider comes before `addDependencyInstance()` with the new one.

When services don't start, `DependencyManager::getMissingDependencies()` lists the required dependencies that nothing provides, and whether a factory for them exists.

## Factories: a service per requester

Normally every service requesting an interface gets the same provider. Sometimes each one needs its own: a logger with its own log level, a connection, a timer factory that knows who it creates timers for. A factory creates them on request. It registers in its `start()`, and only says how to create one:

```c++
class MyFactory final : public AdvancedService<MyFactory> {
    Task<tl::expected<void, Ichor::StartError>> start() final {
        _registration = GetThreadLocalManager().registerFactory<ISomething>(this, this);
        co_return {};
    }

    Task<void> stop() final {
        _registration.reset();
        co_return;
    }

    // Called for every service requesting ISomething. Return the id of the service created for it, or nothing to decline.
    tl::optional<ServiceIdType> createFor(v1::AlwaysNull<ISomething*>, FactoryRequest const &req) {
        return GetThreadLocalManager().createServiceManager<Something, ISomething>(Properties{}, req.priority)->getServiceId();
    }

    friend DependencyManager;
    DependencyTrackerRegistration _registration{};
};
```

Ichor offers what `createFor()` created only to the service it was created for (`req.requester`), and stops and removes it when that service is removed, or when the factory's registration goes away. `req.properties` are the properties the requester registered its dependency with, e.g. a log level.

To share one between requesters, give the factory a `factoryKey()`: requests with the same key get the same service, which is removed when the last of them is removed. No key declines the request. See `examples/factory_example`, which creates one per "scope":

```c++
tl::optional<std::string> factoryKey(v1::AlwaysNull<ISomething*>, FactoryRequest const &req) {
    std::string const *scope = req.properties ? findProperty<std::string>(*req.properties.value(), "scope") : nullptr;
    return scope == nullptr ? tl::optional<std::string>{} : tl::optional<std::string>{*scope};
}
```

When a created service removes itself, e.g. a connection that got lost, its requesters stay without one. Give the factory a `createdServiceLost()` to do something about it. Ichor calls it for each of them, and calls `createFor()` again for those without a service after an `AddTrackerEvent`:

```c++
void createdServiceLost(v1::AlwaysNull<ISomething*>, FactoryRequest const &req) {
    GetThreadLocalEventQueue().pushEvent<AddTrackerEvent>(getServiceId(), typeNameHash<ISomething>());
}
```

A service created by request of another one at another time, such as a connection the other service asks for, is created with `createServiceManagerFor<Impl, Interfaces...>(requesterId, properties, priority)`: it is only offered to that service, and removed together with it.

### Connections on demand

A service that can't do without its connection requests it as a dependency. One that needs connections at some point, or has to deal with one failing, asks the `IClientFactory` for them. `EtcdV2Service` does both, for its main connection and for watches:

```c++
tl::expected<ConnectionRef<IHttpConnectionService>, ConnectError> conn = co_await _clientFactory->connect(this, Properties{...});
if(!conn) {
    // couldn't connect, or we have to stop
}
auto response = co_await (*conn)->sendAsync(HttpMethod::get, "/", {}, {});
```

A service whose required connection is lost stops, and starts again with a new connection. `ClientFactory` waits 100 ms before making one, and twice as long every next time up to 30 seconds, until a connection lasted that long. The same goes for a connection that couldn't be made in the first place. This needs timers: without a `TimerFactoryFactory` (or `IOUringTimerFactoryFactory`) the service stays stopped. Connections of `connect()` aren't replaced, that is up to the service.

A connection that goes silent, e.g. because of an unplugged cable, isn't lost until something notices. TCP connections let the operating system check that the peer is still there, and clients of the boost `WsConnectionService` ping the server. Both take 5 minutes by default, see their `IdleTimeoutMs` property.

The `ConnectionRef` owns the connection and closes it when destroyed. When the connection is lost, requests waiting for a response get an error. Check `isOpen()` after a `co_await` of anything else: using a connection that isn't open terminates the program. Connections also close when quitting, even if the service still has requests in flight.

Ichor waits for the coroutines of a service before stopping it, so make those using a connection finish:

```c++
void onStopRequested() final {
    _clientFactory->closeConnections(this);
}
```

`registerDependencyTracker()` still gives the raw requests (`DependencyRequestEvent` and `DependencyUndoRequestEvent`) for everything else.

## Extra Resources

[How to Use C++ Dependency Injection to Write Maintainable Software - Francesco Zoffoli CppCon 2022](https://www.youtube.com/watch?v=l6Y9PqyK1Mc)

[Cody Morterud's blog](https://www.codymorterud.com/design/2018/09/07/dependency-injection-cpp.html)

[C++Now 2019: Kris Jusiak “Dependency Injection - a 25-dollar term for a 5-cent concept”](https://www.youtube.com/watch?v=yVogS4NbL6U)
