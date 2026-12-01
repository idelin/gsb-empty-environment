#pragma once

#include <cstdint>
#include <limits>
#include <type_traits>

namespace tspec {

// SplitMix64 based pseudo-random number generator.
//
// Deterministic for a given seed, stateless between draws apart from the
// internal counter, and free of any external dependency. It implements the
// uniform_random_bit_generator concept so it can also be used with the
// standard <random> distributions.
class SplitMix64Rng {
public:
    using result_type = std::uint64_t;

    explicit SplitMix64Rng(std::uint64_t seed) noexcept : state_(seed) {}

    static constexpr result_type min() noexcept {
        return std::numeric_limits<result_type>::min();
    }

    static constexpr result_type max() noexcept {
        return std::numeric_limits<result_type>::max();
    }

    result_type operator()() noexcept {
        state_ += 0x9e3779b97f4a7c15ULL;
        std::uint64_t z = state_;
        z = (z ^ (z >> 30U)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27U)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31U);
    }

    // Uniform sample in [0, 1).
    double uniform01() noexcept {
        // Use the top 53 bits for a double-precision uniform value.
        constexpr std::uint64_t mask53 = (std::uint64_t{1} << 53U) - 1U;
        const double value =
            static_cast<double>(operator()() & mask53) * (1.0 / 9007199254740992.0);
        return value;
    }

    // Uniform sample in (0, 1), never exactly zero. Required for rejection
    // tests so that an acceptance probability of 1 always succeeds.
    double uniformPositive() noexcept {
        constexpr std::uint64_t mask53 = (std::uint64_t{1} << 53U) - 1U;
        const std::uint64_t bits = (operator()() & mask53) + 1U;
        return static_cast<double>(bits) * (1.0 / 9007199254740992.0);
    }

private:
    std::uint64_t state_;
};

// Adapter that exposes uniform01()/uniformPositive() on top of any standard
// uniform_random_bit_generator (std::mt19937, std::mt19937_64, ...).
template <typename Engine>
class StdEngineRng {
public:
    using result_type = typename Engine::result_type;

    explicit StdEngineRng(Engine engine) : engine_(std::move(engine)) {}

    static constexpr result_type min() { return Engine::min(); }
    static constexpr result_type max() { return Engine::max(); }

    result_type operator()() { return engine_(); }

    double uniform01() {
        using Unsigned = typename std::make_unsigned<result_type>::type;
        constexpr Unsigned range =
            static_cast<Unsigned>(max()) - static_cast<Unsigned>(min());
        const Unsigned span = range - static_cast<Unsigned>(1);
        const Unsigned shifted =
            static_cast<Unsigned>(operator()()) - static_cast<Unsigned>(min());
        return static_cast<double>(shifted) /
               (static_cast<double>(span) + 1.0);
    }

    double uniformPositive() {
        const double value = uniform01();
        if (value == 0.0) {
            return 1.0 / 9007199254740992.0;
        }
        return value;
    }

private:
    Engine engine_;
};

}  // namespace tspec
