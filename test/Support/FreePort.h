#pragma once

#include <cstdint>

#if (defined(WIN32) || defined(_WIN32) || defined(__WIN32)) && !defined(__CYGWIN__)
/// The tests don't run in parallel on Windows
inline uint16_t freeTcpPort() {
    return 8001;
}
#else
#include <cstdio>
#include <cstdlib>
#include <fmt/base.h>
#include <fstream>
#include <random>
#include <utility>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#if defined(__linux__)
#include <cstddef>
#include <sys/un.h>
#endif

/// The ports Linux picks the local port of an outgoing connection from (net.ipv4.ip_local_port_range), or Linux's default when that can't be read
inline std::pair<uint16_t, uint16_t> ephemeralPortRange() {
    std::ifstream file("/proc/sys/net/ipv4/ip_local_port_range");
    uint32_t low{};
    uint32_t high{};
    if(file >> low >> high && low <= high && high <= 65'535) {
        return {static_cast<uint16_t>(low), static_cast<uint16_t>(high)};
    }
    return {32'768, 60'999};
}

/// Reserves port for the tests in this process until it exits: freeTcpPort, in any test process, doesn't pick it anymore. False when a test
/// process already reserved it.
/// On Linux it binds an abstract unix socket named after the port, which the kernel releases when the process exits, however it exits, and
/// which leaves no files behind. Elsewhere it reserves nothing.
inline bool reserveTcpPort(uint16_t port) {
#if defined(__linux__)
    int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if(fd < 0) {
        return false;
    }
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    // An abstract name starts with a 0 byte, and is as long as the given length says, without a terminating 0
    int const nameLength = std::snprintf(address.sun_path + 1, sizeof(address.sun_path) - 1, "ichor-test-port-%u", static_cast<unsigned>(port));
    auto const length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + static_cast<size_t>(nameLength));
    if(::bind(fd, reinterpret_cast<sockaddr *>(&address), length) != 0) {
        ::close(fd);
        return false;
    }
    // Left open: closing it would end the reservation
    return true;
#else
    static_cast<void>(port);
    return true;
#endif
}

/// A TCP port on 127.0.0.1 that nothing listens on, for a test's server, so that tests running at the same time don't use the same one.
/// It's picked from outside the ephemeral range, so that it can't become the local port of an outgoing connection: neither one of another test, nor
/// that of a client trying to connect to it before the server listens (which would connect to itself). And it's reserved (reserveTcpPort), so that
/// another test can't pick it before this one's server binds it. With few ports outside the ephemeral range (1024-1999 and 65001-65535 with
/// Linux's range set to 2000-65000), that happened often enough to make tests fail.
inline uint16_t freeTcpPort() {
    // binding the ones below takes privileges
    constexpr uint32_t lowestPort = 1'024;
    auto const [ephemeralLow, ephemeralHigh] = ephemeralPortRange();
    // the ports [lowestPort, ephemeralLow) and (ephemeralHigh, 65535]
    uint32_t const below = ephemeralLow > lowestPort ? ephemeralLow - lowestPort : 0;
    uint32_t const above = 65'535u - ephemeralHigh;
    if(below + above == 0) {
        fmt::println(stderr, "freeTcpPort: the ephemeral port range {}-{} leaves no ports for the tests' servers", ephemeralLow, ephemeralHigh);
        std::abort();
    }

    std::random_device rd;
    std::uniform_int_distribution<uint32_t> distribution{0, below + above - 1};
    for(int attempt = 0; attempt < 1'000; attempt++) {
        auto const pick = distribution(rd);
        auto const port = static_cast<uint16_t>(pick < below ? lowestPort + pick : ephemeralHigh + 1 + (pick - below));
        if(!reserveTcpPort(port)) {
            continue;
        }
        int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if(fd < 0) {
            continue;
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bool const free = ::bind(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0 && ::listen(fd, 1) == 0;
        ::close(fd);
        if(free) {
            return port;
        }
    }
    // a server given port 0 would listen on a random one, which its client wouldn't know
    fmt::println(stderr, "freeTcpPort: found no free port outside the ephemeral port range {}-{}", ephemeralLow, ephemeralHigh);
    std::abort();
}
#endif
