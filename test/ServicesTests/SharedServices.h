#pragma once

// The services the files of ServicesTests create, and what Ichor instantiates for each of them: their lifecycle manager, with the parts of
// the service it uses.
// That code is most of what compiling ServicesTests costs, and it's the same for every file and every queue (variant). The files in Shared/
// compile it once for all of them, in parallel, and the other files only declare it (extern template).
// A service missing here still works: the files that create it compile its code themselves. Not here: services whose code depends on the
// variant (TimerStateTransitionsService).

#include "Shared/IchorServices.h"
#include "Shared/DependenciesServices.h"
#include "Shared/FrameworkAndTrackerServices.h"
#include "Shared/ConstructorInjectionServices.h"
