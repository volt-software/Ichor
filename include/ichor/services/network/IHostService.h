#pragma once

#include <ichor/Deadline.h>
#include <cstdint>

namespace Ichor::v1 {
    class IHostService {
    public:
        virtual void setDeadline(RelativeDeadline deadline) = 0;
        virtual RelativeDeadline getDeadline() = 0;

    protected:
        ~IHostService() = default;
    };
}
