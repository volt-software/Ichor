#pragma once

#include <ichor/Deadline.h>
#include <cstdint>
#include <string_view>
#include <ichor/Common.h>
#include <ichor/Enums.h>
#include <ichor/stl/CompilerSpecific.h>
#include <ichor/CoreTypes.h>
#include <ichor/Uuid.h>

namespace Ichor {
    class IService {
    public:
        virtual ~IService() = default;

        /// Process-local unique service id
        /// \return id
        [[nodiscard]] ICHOR_PURE_FUNC_ATTR virtual ServiceIdType getServiceId() const noexcept = 0;

        /// Global unique service id
        /// \return gid
        [[nodiscard]] ICHOR_PURE_FUNC_ATTR virtual Uuid getServiceGid() const noexcept = 0;

        /// Name of the user-specified service (e.g. CoutFrameworkLogger)
        /// \return
        [[nodiscard]] ICHOR_PURE_FUNC_ATTR virtual std::string_view getServiceName() const noexcept = 0;

        [[nodiscard]] virtual ServiceState getServiceState() const noexcept = 0;

        [[nodiscard]] virtual RelativeDeadline getServiceDeadline() const noexcept = 0;

        virtual void setServiceDeadline(RelativeDeadline deadline) noexcept = 0;

        [[nodiscard]] virtual bool isStarted() const noexcept = 0;

        /// The settings of the service. Change them with DependencyManager::updateProperties(), read them with getProperty()/findProperty() from
        /// ichor/PropertyAccess.h (and don't keep references to the values: an update replaces them). What other services can select it by are
        /// its labels, see ServiceMeta.
        [[nodiscard]] virtual const Properties& getProperties() const noexcept = 0;
    };
}
