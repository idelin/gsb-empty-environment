#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <random>

#include "gpon/secure.hpp"

namespace gponsec {

// Produces fresh 128-bit data encryption keys. The TC stack may inject its
// own FIPS-certified RNG / hardware TRNG through this callback; the default
// source mixes std::random_device with timing and address entropy.
using KeyGenerator = std::function<Key128()>;

// Default software key generator (best-effort unpredictable; production
// stacks should supply a certified entropy source).
inline Key128 defaultGenerateKey128() {
    std::random_device rd;
    uint64_t seed = 0;
    seed ^= static_cast<uint64_t>(rd()) << 32;
    seed ^= static_cast<uint64_t>(rd());
    seed ^= static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    seed ^= reinterpret_cast<uintptr_t>(&seed);
    std::mt19937_64 rng(seed);
    Key128 key{};
    for (size_t i = 0; i < key.size(); i += 8) {
        const uint64_t word = rng();
        for (size_t j = 0; j < 8 && i + j < key.size(); ++j) {
            key[i + j] = static_cast<uint8_t>((word >> (8 * j)) & 0xFFu);
        }
    }
    return key;
}

inline KeyGenerator defaultKeyGenerator() {
    return [] { return defaultGenerateKey128(); };
}

// Deterministic generator for tests and reproducible simulations:
// successive keys are a splitmix64 stream seeded by `seed`.
inline KeyGenerator deterministicKeyGenerator(uint64_t seed) {
    return [state = seed]() mutable -> Key128 {
        auto splitmix64 = [](uint64_t& x) -> uint64_t {
            x += 0x9E3779B97F4A7C15ULL;
            uint64_t z = x;
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
            return z ^ (z >> 31);
        };
        Key128 key{};
        for (size_t i = 0; i < key.size(); i += 8) {
            const uint64_t word = splitmix64(state);
            for (size_t j = 0; j < 8 && i + j < key.size(); ++j) {
                key[i + j] = static_cast<uint8_t>((word >> (8 * j)) & 0xFFu);
            }
        }
        return key;
    };
}

} // namespace gponsec
