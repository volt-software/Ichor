#pragma once

// What the lists of services in this directory need: the services, and macros that declare (extern template) what Ichor instantiates for
// a service, or instantiate it in the .cpp of that list (SERVICES_TESTS_INSTANTIATE). See ../SharedServices.h.

#include "../ServicesTests.h"
#include <ichor/services/clock/ChronoClock.h>
#include <ichor/services/logging/CoutLogger.h>
#include <ichor/services/logging/LoggerFactory.h>
#include <ichor/services/metrics/EventStatisticsService.h>
#include <ichor/services/timer/ITimerTimerFactory.h>
#include <ichor/services/timer/TimerFactoryFactory.h>
#if defined(ICHOR_USE_LIBURING)
#include <ichor/services/timer/IOUringTimerFactoryFactory.h>
#endif
// Some of the tests' services need these included before them
#include "../../TestServices/UselessService.h"
#include "../../TestServices/DependencyService.h"
#include "../../TestServices/AddEventHandlerDuringEventHandlingService.h"
#include "../../TestServices/AsyncBroadcastService.h"
#include "../../TestServices/AsyncDependencyTrackerService.h"
#include "../../TestServices/AwaitingDependencyService.h"
#include "../../TestServices/ConstructorInjectionTestServices.h"
#include "../../TestServices/CreateTimerService.h"
#include "../../TestServices/DependencyTrackerService.h"
#include "../../TestServices/FailOnStartService.h"
#include "../../TestServices/MixingInterfacesService.h"
#include "../../TestServices/PrivateHandlersService.h"
#include "../../TestServices/QuitOnStartWithDependenciesService.h"
#include "../../TestServices/RemoveAfterAwaitedStopService.h"
#include "../../TestServices/RequestsLoggingService.h"
#include "../../TestServices/RequiredMultipleService.h"
#include "../../TestServices/StopUsingDependencyService.h"
#include "../../TestServices/TimerFactoryEdgeCaseServices.h"
#include "../../TestServices/TimerFactoryUserService.h"
#include "../../TestServices/TimerRunsOnceService.h"
#include "../../TestServices/TimerWhileCreatingTimersService.h"
#include "../../../examples/common/DebugService.h"

#if defined(SERVICES_TESTS_INSTANTIATE)
#define SERVICES_TESTS_TEMPLATE template
#else
#define SERVICES_TESTS_TEMPLATE extern template
#endif

// Only the lifecycle managers: instantiating one instantiates what it uses of its service's AdvancedService or ConstructorInjectionService.
// Explicitly instantiating those as well doesn't work: ConstructorInjectionService has members for every kind of dependency, which only
// compile for the kinds the service has, and AdvancedService's constructors, of which only one exists for a service, then look undefined to
// clang-tidy (modernize-use-equals-delete).
// Services without dependencies
#define SERVICES_TESTS_LIFECYCLE(Service, ...) \
    SERVICES_TESTS_TEMPLATE class Ichor::v1::Detail::LifecycleManager<Service __VA_OPT__(,) __VA_ARGS__>
// Services with dependencies
#define SERVICES_TESTS_DEPENDENCY_LIFECYCLE(Service, ...) \
    SERVICES_TESTS_TEMPLATE class Ichor::v1::Detail::DependencyLifecycleManager<Service __VA_OPT__(,) __VA_ARGS__>
// Services using constructor injection
#define SERVICES_TESTS_CONSTRUCTOR_INJECTION(Service, ...) \
    SERVICES_TESTS_TEMPLATE class Ichor::v1::Detail::DependencyLifecycleManager<Ichor::ConstructorInjectionService<Service> __VA_OPT__(,) __VA_ARGS__>

// The macros take the service as their first argument, which can't have commas
using RequiredDependencyService = DependencyService<IUselessService, DependencyFlags::REQUIRED>;
using MultipleDependencyService = DependencyService<IUselessService, DependencyFlags::ALLOW_MULTIPLE>;
using RequiredMultipleDependencyService = DependencyService<IUselessService, DependencyFlags::REQUIRED | DependencyFlags::ALLOW_MULTIPLE>;
using UselessTrackerService = DependencyTrackerService<IUselessService, UselessService, IUselessService>;
using Useless2TrackerService = DependencyTrackerService<IUselessService, UselessService2, IUselessService>;
using UselessAsyncTrackerService = AsyncDependencyTrackerService<IUselessService, UselessService, IUselessService>;
using Useless2AsyncTrackerService = AsyncDependencyTrackerService<IUselessService, UselessService2, IUselessService>;
