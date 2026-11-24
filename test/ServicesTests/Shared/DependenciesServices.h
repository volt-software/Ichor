#pragma once

// The services of the dependencies tests (ServicesTests.cpp). Instantiated by DependenciesServices.cpp, see ../SharedServices.h.

#include "Services.h"

SERVICES_TESTS_LIFECYCLE(FailOnStartService, IFailOnStartService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(FailOnStartWithDependenciesService, IFailOnStartService);
SERVICES_TESTS_LIFECYCLE(MixServiceOne, IMixOne, IMixTwo);
SERVICES_TESTS_LIFECYCLE(MixServiceTwo, IMixOne, IMixTwo);
SERVICES_TESTS_LIFECYCLE(MixServiceThree, IMixOne, IMixTwo);
SERVICES_TESTS_LIFECYCLE(MixServiceFour, IMixOne, IMixTwo);
SERVICES_TESTS_LIFECYCLE(MixServiceFive, IMixOne, IMixTwo);
SERVICES_TESTS_LIFECYCLE(MixServiceSix, IMixOne, IMixTwo);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(CheckMixService, ICountService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(QuitOnStartWithDependenciesService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(RequiredMultipleService, ICountService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(RequiredMultipleService2, ICountService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(RequiredDependencyService, ICountService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(MultipleDependencyService, ICountService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(RequiredMultipleDependencyService, ICountService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(AwaitingDependencyService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(StopUsingDependencyService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(RemoveAfterAwaitedStopService<false>, IRemoveAfterAwaitedStopService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(RemoveAfterAwaitedStopService<true>, IRemoveAfterAwaitedStopService);
SERVICES_TESTS_DEPENDENCY_LIFECYCLE(DependingOnRemoveAfterAwaitedStopService);
