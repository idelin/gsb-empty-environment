#include "gsb/auth/rng_clock.hpp"

#include <chrono>
#include <random>
#include <cstring>

namespace gsb::auth {

namespace {

std::uint64_t splitmix64(std::uint64_t& state) {
  std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
  return z ^ (z >> 31);
}

std::uint64_t entropySeed() {
  std::uint64_t seed = static_cast<std::uint64_t>(
      std::chrono::steady_clock::now().time_since_epoch().count());
  seed ^= reinterpret_cast<std::uintptr_t>(&seed);
  // std::random_device is backed by the OS entropy source on hosted targets;
  // embedded integrations without one should inject a custom IRng.
  std::random_device device;
  seed ^= static_cast<std::uint64_t>(device()) << 32;
  seed ^= device();
  return seed;
}

}  // namespace

SystemRng::SystemRng() : state_(entropySeed()) {}

void SystemRng::generate(std::uint8_t* output, std::size_t length) {
  std::size_t offset = 0;
  while (offset < length) {
    const std::uint64_t word = splitmix64(state_);
    const std::size_t chunk = length - offset < sizeof(word) ? length - offset : sizeof(word);
    std::memcpy(output + offset, &word, chunk);
    offset += chunk;
  }
}

DeterministicRng::DeterministicRng(std::uint64_t seed) : state_(seed) {}

std::uint64_t DeterministicRng::nextWord() {
  ++words_;
  return splitmix64(state_);
}

void DeterministicRng::generate(std::uint8_t* output, std::size_t length) {
  std::size_t offset = 0;
  while (offset < length) {
    const std::uint64_t word = nextWord();
    const std::size_t chunk = length - offset < sizeof(word) ? length - offset : sizeof(word);
    std::memcpy(output + offset, &word, chunk);
    offset += chunk;
  }
}

std::uint64_t SystemClock::nowMs() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}

std::shared_ptr<IRng> defaultRng() {
  return std::make_shared<SystemRng>();
}

std::shared_ptr<IClock> defaultClock() {
  return std::make_shared<SystemClock>();
}

}  // namespace gsb::auth
