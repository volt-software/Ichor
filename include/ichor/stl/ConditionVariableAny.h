#pragma once

#include <ichor/stl/ConditionVariable.h>

namespace Ichor::v1 {
    /// ConditionVariable already works with every type of mutex
    template <typename MutexT>
    using ConditionVariableAny = ConditionVariable;
}
