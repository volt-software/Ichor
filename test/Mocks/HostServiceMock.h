#pragma once

#include <ichor/services/network/IHostService.h>

struct HostServiceMock : public IHostService, public AdvancedService<HostServiceMock> {
    HostServiceMock(DependencyRegister &reg, Properties props) : AdvancedService<HostServiceMock>(std::move(props)) {}

    void setDeadline(RelativeDeadline _deadline) final {
        deadline = _deadline;
    }

    RelativeDeadline getDeadline() final {
        return deadline;
    }

    RelativeDeadline deadline{};
};
