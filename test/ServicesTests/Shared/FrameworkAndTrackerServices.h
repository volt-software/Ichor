#pragma once

// The services of the framework services and dependency trackers tests. Instantiated by FrameworkAndTrackerServices.cpp, see ../SharedServices.h.

#include "Services.h"

SERVICES_TESTS_LIFECYCLE(UselessService, IUselessService);
SERVICES_TESTS_LIFECYCLE(UselessService2, IUselessService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(UselessTrackerService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(Useless2TrackerService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(UselessAsyncTrackerService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(Useless2AsyncTrackerService);
SERVICES_TESTS_LIFECYCLE(AsyncBroadcastService, IAsyncBroadcastService);
SERVICES_TESTS_LIFECYCLE(AddEventHandlerDuringEventHandlingService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(PrivateHandlersService, IPrivateHandlersService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(RequestsLoggingService, IRequestsLoggingService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(DebugService, IDebugService);
