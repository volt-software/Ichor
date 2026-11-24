#pragma once

#include <thread>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <ichor/DependencyManager.h>
#include <ichor/services/logging/CoutFrameworkLogger.h>
#include <ichor/ichor-mimalloc.h>

using namespace Ichor;
using namespace Ichor::v1;

inline void waitForRunning(DependencyManager &dm) {
    while(!dm.isRunning()) {
        std::this_thread::sleep_for(1ms);
    }
}

inline void runForOrQueueEmpty(DependencyManager &dm) {
#ifdef ICHOR_MUSL
    // likely that is run on a slower device or in emulation, requiring more time.
    std::this_thread::sleep_for(50ms);
    dm.runForOrQueueEmpty(1'000ms);
#else
    dm.runForOrQueueEmpty();
#endif
}

class ExceptionMatcher final : public Catch::Matchers::MatcherBase<std::exception> {
public:
    ExceptionMatcher() = default;
    ~ExceptionMatcher() final = default;

    bool match(std::exception const& ex) const final {
        return true;
    }

    std::string describe() const final {
        return "match exception exactly"; // by not providing custom logic to REQUIRE_THROWS_MATCHES :)
    }
};

#define NAMEOF(x) #x

namespace Ichor::v1::Detail {
    constinit thread_local extern DependencyManager *_local_dm;
}

// Minimal coroutine type that starts eagerly and destroys itself when done, to test awaitables without a DependencyManager.
struct EagerCoroutine {
    struct promise_type {
        EagerCoroutine get_return_object() noexcept { return {}; }
        std::suspend_never initial_suspend() noexcept { return {}; }
        std::suspend_never final_suspend() noexcept { return {}; }
        void return_void() noexcept {}
        void unhandled_exception() noexcept { std::terminate(); }
    };
};
