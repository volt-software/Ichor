#pragma once

// Ichor's services, which the timer and framework services tests use. Instantiated by IchorServices.cpp, see ../SharedServices.h.

#include "Services.h"

SERVICES_TESTS_LIFECYCLE(CoutFrameworkLogger, IFrameworkLogger);
SERVICES_TESTS_LIFECYCLE(ChronoClock, IClock);
SERVICES_TESTS_LIFECYCLE(CoutLogger, ILogger);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(LoggerFactory<CoutLogger>, ILoggerFactory);
SERVICES_TESTS_LIFECYCLE(TimerFactoryFactory);
SERVICES_TESTS_TEMPLATE class Ichor::v1::Detail::LifecycleManager<TimerFactoryFactory, ITimerTimerFactory>;
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(EventStatisticsService, IEventStatisticsService);
#if defined(ICHOR_USE_LIBURING)
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(IOUringTimerFactoryFactory);
SERVICES_TESTS_TEMPLATE class Ichor::v1::Detail::DependencyLifecycleManager<IOUringTimerFactoryFactory, ITimerTimerFactory>;
#endif
