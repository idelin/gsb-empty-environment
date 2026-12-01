#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

namespace cgv2 {

// Memory quantities are always expressed in bytes.  kUnlimited mirrors the
// "max" token accepted by the cgroup v2 memory.high / memory.max interfaces.
using Bytes = std::uint64_t;
using Pid = std::int32_t;
using Pages = std::uint64_t;

inline constexpr Bytes kUnlimited = std::numeric_limits<Bytes>::max();
inline constexpr std::uint64_t kU64Max = std::numeric_limits<std::uint64_t>::max();
inline constexpr std::uint64_t kDefaultPageSize = 4096U;

enum class Controller : std::uint8_t {
  Cpu = 0,
  Memory = 1,
  Io = 2,
  Pids = 3,
};

using ControllerMask = std::uint8_t;

constexpr ControllerMask controllerBit(Controller controller) noexcept {
  return static_cast<ControllerMask>(
      ControllerMask{1} << static_cast<ControllerMask>(controller));
}

constexpr ControllerMask kAllControllers =
    static_cast<ControllerMask>((ControllerMask{1} << 4U) - ControllerMask{1});

constexpr bool hasBit(ControllerMask mask, Controller controller) noexcept {
  return (mask & controllerBit(controller)) != 0U;
}

constexpr bool anyBit(ControllerMask mask) noexcept {
  return mask != 0U;
}

inline constexpr int kMinOomScoreAdj = -1000;
inline constexpr int kMaxOomScoreAdj = 1000;

enum class PressureState : std::uint8_t {
  Normal = 0,
  SoftThrottle = 1,
  Reclaim = 2,
  Oom = 3,
};

}  // namespace cgv2
