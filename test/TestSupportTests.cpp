// What the other tests rely on to run in parallel (test/Support)
#include "Common.h"
#include "Support/FreePort.h"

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
