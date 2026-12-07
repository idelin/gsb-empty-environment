#include "pkmv2/sources.hpp"

#include <chrono>
#include <random>

namespace pkmv2 {

std::uint64_t SystemClock::nowMillis() const {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

ManualClock::ManualClock(std::uint64_t nowMillis) : nowMillis_(nowMillis) {}

std::uint64_t ManualClock::nowMillis() const {
    return nowMillis_;
}

void ManualClock::advance(std::uint64_t milliseconds) {
    nowMillis_ += milliseconds;
}

void ManualClock::set(std::uint64_t nowMillis) {
    nowMillis_ = nowMillis;
}

Bytes RandomSource::generate(std::size_t size) {
    Bytes result(size);
    fill(result.data(), size);
    return result;
}

void SystemRandom::fill(Byte* output, std::size_t size) {
    static thread_local std::mt19937_64 rng(
        static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count()) ^
        static_cast<std::uint64_t>(std::random_device{}()));
    std::uniform_int_distribution<unsigned int> distribution(0, 255);
    for (std::size_t i = 0; i < size; ++i) {
        output[i] = static_cast<Byte>(distribution(rng));
    }
}

DeterministicRandom::DeterministicRandom(std::uint64_t seed) : seed_(seed) {}

void DeterministicRandom::fill(Byte* output, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        std::uint64_t state = seed_ + callCount_ * 0x9E3779B97F4A7C15ULL +
                             static_cast<std::uint64_t>(i) *
                                 0xBF58476D1CE4E5B9ULL;
        state += 0x9E3779B97F4A7C15ULL;
        state = (state ^ (state >> 30)) * 0xBF58476D1CE4E5B9ULL;
        state = (state ^ (state >> 27)) * 0x94D049BB133111EBULL;
        state ^= state >> 31;
        output[i] = static_cast<Byte>(state & 0xFFU);
    }
    ++callCount_;
}

std::shared_ptr<Clock> defaultClock() {
    return std::make_shared<SystemClock>();
}

std::shared_ptr<RandomSource> defaultRandom() {
    return std::make_shared<SystemRandom>();
}

}  // namespace pkmv2
