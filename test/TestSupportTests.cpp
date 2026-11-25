// What the other tests rely on to run in parallel (test/Support)
#include "Common.h"
#include "Support/FreePort.h"
#include "Support/TestEnvironment.h"
#if defined(ICHOR_USE_MIMALLOC)
#include <mimalloc.h>
#include <cstdlib>
#include <memory>

TEST_CASE("TestSupportTests: the tests allocate with mimalloc") {
    // TestEnvironment.cpp replaces malloc and operator new with mimalloc's. mi_check_owned walks this thread's heap: mi_is_in_heap_region
    // doesn't know every region on 32 bits.
    // NOLINTNEXTLINE(cppcoreguidelines-no-malloc): malloc itself is what this tests
    void *allocated = std::malloc(16);
    REQUIRE(mi_check_owned(allocated));
    // NOLINTNEXTLINE(cppcoreguidelines-no-malloc): see above
    std::free(allocated);
    auto const created = std::make_unique<int>(1);
    REQUIRE(mi_check_owned(created.get()));
}
#endif

TEST_CASE("TestSupportTests: the precompiled header doesn't change whether a test is optimized") {
    // TestEnvironment.cpp is compiled without it. gcc's precompiled header keeps the __OPTIMIZE__ that fmt's #pragma GCC optimize defines
    // and undefines again, which is why test/CMakeLists.txt doesn't use one for gcc without optimizations.
#if defined(__OPTIMIZE__)
    constexpr bool optimized = true;
#else
    constexpr bool optimized = false;
#endif
    REQUIRE(optimized == testEnvironmentCompiledOptimized());
}

#if !defined(_WIN32)
#include <algorithm>
#include <fstream>
#include <vector>

TEST_CASE("TestSupportTests: ephemeralPortRange is the kernel's") {
    std::ifstream file("/proc/sys/net/ipv4/ip_local_port_range");
    uint32_t low{};
    uint32_t high{};
    if(!(file >> low >> high)) {
        SKIP("no /proc/sys/net/ipv4/ip_local_port_range");
    }
    auto const [ephemeralLow, ephemeralHigh] = ephemeralPortRange();
    REQUIRE(ephemeralLow == low);
    REQUIRE(ephemeralHigh == high);
}

TEST_CASE("TestSupportTests: freeTcpPort picks ports outside the ephemeral range") {
    // A port inside it can be taken by another test's outgoing connection before the server binds it, or by the client itself, connecting to it
    // before the server listens: it then connects to itself. Ports 20000-31999 used to be assumed to be outside it, which they're not everywhere.
    auto const [ephemeralLow, ephemeralHigh] = ephemeralPortRange();
    // Each one stays reserved until the process exits, so not too many: the other tests need them
    for(int i = 0; i < 100; i++) {
        auto const port = freeTcpPort();
        REQUIRE(port >= 1'024);
        REQUIRE((port < ephemeralLow || port > ephemeralHigh));
    }
}

#if defined(__linux__)
TEST_CASE("TestSupportTests: freeTcpPort reserves the port for this test") {
    // Two tests running at the same time could pick the same port: both find it free, then one of their servers can't bind it. That test then
    // waited for its server until it timed out.
    auto const port = freeTcpPort();
    REQUIRE_FALSE(reserveTcpPort(port));

    constexpr size_t count = 50;
    std::vector<uint16_t> ports;
    ports.reserve(count);
    for(size_t i = 0; i < count; i++) {
        ports.push_back(freeTcpPort());
    }
    std::ranges::sort(ports);
    REQUIRE(std::ranges::adjacent_find(ports) == ports.end());
    REQUIRE_FALSE(std::ranges::binary_search(ports, port));
}
#endif
#endif
