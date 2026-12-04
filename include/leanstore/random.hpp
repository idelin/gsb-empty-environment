#pragma once

#include <cstddef>
#include <cstdint>
#include <random>

namespace leanstore {

// Small deterministic random source used by cooling sampling and tests.
class Random {
  std::mt19937_64 engine_;

public:
  explicit Random(std::uint64_t seed = 0x4C65616E53746F72ULL) noexcept
      : engine_(seed) {}

  std::uint64_t nextU64() noexcept { return engine_(); }

  std::size_t nextIndex(std::size_t bound) noexcept {
    if (bound == 0) {
      return 0;
    }
    return static_cast<std::size_t>(
        engine_() % static_cast<std::uint64_t>(bound));
  }
};

}  // namespace leanstore
