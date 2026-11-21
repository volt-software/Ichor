#include <ichor/Uuid.h>
#include <array>
#include <random>

namespace {
    // xoshiro256** 1.0, see https://prng.di.unimi.it/. Fast, 256 bits of state, not cryptographically secure: the ids only have to be unique.
    class Xoshiro256StarStar final {
    public:
        Xoshiro256StarStar() {
            std::random_device rd;
            // std::random_device gives 32 bits per call, the state is expanded from 128 bits with splitmix64 as the authors recommend,
            // which also makes sure it isn't all zeroes.
            uint64_t seed = (static_cast<uint64_t>(rd()) << 32u) | rd();
            uint64_t seed2 = (static_cast<uint64_t>(rd()) << 32u) | rd();
            _state[0] = splitmix64(seed);
            _state[1] = splitmix64(seed);
            _state[2] = splitmix64(seed2);
            _state[3] = splitmix64(seed2);
        }

        uint64_t next() noexcept {
            uint64_t const result = rotl(_state[1] * 5u, 7) * 9u;
            uint64_t const t = _state[1] << 17u;
            _state[2] ^= _state[0];
            _state[3] ^= _state[1];
            _state[1] ^= _state[2];
            _state[0] ^= _state[3];
            _state[2] ^= t;
            _state[3] = rotl(_state[3], 45);
            return result;
        }

    private:
        static constexpr uint64_t rotl(uint64_t x, int k) noexcept {
            return (x << k) | (x >> (64 - k));
        }

        static constexpr uint64_t splitmix64(uint64_t &x) noexcept {
            uint64_t z = (x += 0x9E37'79B9'7F4A'7C15u);
            z = (z ^ (z >> 30u)) * 0xBF58'476D'1CE4'E5B9u;
            z = (z ^ (z >> 27u)) * 0x94D0'49BB'1331'11EBu;
            return z ^ (z >> 31u);
        }

        std::array<uint64_t, 4> _state{};
    };
}

Ichor::Uuid Ichor::v1::Detail::generateRandomUuid() noexcept {
    thread_local Xoshiro256StarStar rng;

    Uuid id{rng.next(), rng.next()};
    // RFC 9562: version 4 in the 4 most significant bits of octet 6, variant 0b10 in the 2 most significant bits of octet 8
    id.high = (id.high & 0xFFFF'FFFF'FFFF'0FFFu) | 0x0000'0000'0000'4000u;
    id.low = (id.low & 0x3FFF'FFFF'FFFF'FFFFu) | 0x8000'0000'0000'0000u;
    return id;
}
