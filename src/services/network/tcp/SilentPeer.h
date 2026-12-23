#pragma once

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <algorithm>
#include <cstdint>
#include <limits>

namespace Ichor::v1::Detail {
    /// Makes connected socket fail with ETIMEDOUT if nothing arrives from its peer for idleTimeoutMs, not even an acknowledgement: neither of what was
    /// sent, nor of the keepalive probes the operating system sends when there is nothing else. The peer's operating system answers those, whatever
    /// the peer does. Without this, waiting for a peer that went away silently takes forever.
    /// Probes are sent in whole seconds: with less than 2 seconds it takes up to 2.
    /// \return false if the operating system didn't accept (part of) it
    [[nodiscard]] inline bool detectSilentPeer(int socket, uint64_t idleTimeoutMs) noexcept {
        if(idleTimeoutMs == 0) {
            return true;
        }

        auto const set = [socket](int level, int option, auto value) {
            return ::setsockopt(socket, level, option, &value, sizeof(value)) == 0;
        };
        // The most Linux takes
        constexpr uint64_t maxSeconds = 32'767;
        constexpr int probes = 10;

        // Half of the time without probes, probes during the other half
        bool ok = set(IPPROTO_TCP, TCP_KEEPIDLE, static_cast<int>(std::clamp<uint64_t>(idleTimeoutMs / 2'000, 1, maxSeconds)));
        ok = set(IPPROTO_TCP, TCP_KEEPINTVL, static_cast<int>(std::clamp<uint64_t>(idleTimeoutMs / 2'000 / probes, 1, maxSeconds))) && ok;
        ok = set(IPPROTO_TCP, TCP_KEEPCNT, probes) && ok;
#ifdef TCP_USER_TIMEOUT
        // No probes are sent while something isn't acknowledged. Linux also uses it instead of the number of probes.
        ok = set(IPPROTO_TCP, TCP_USER_TIMEOUT, static_cast<unsigned int>(std::min<uint64_t>(idleTimeoutMs, std::numeric_limits<int>::max()))) && ok;
#endif
        return set(SOL_SOCKET, SO_KEEPALIVE, 1) && ok;
    }
}
