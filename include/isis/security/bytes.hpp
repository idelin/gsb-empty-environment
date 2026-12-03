#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace isis::security {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;
using Clock = std::chrono::system_clock;
using TimePoint = Clock::time_point;

// IS-IS uses six-octet system IDs in the deployments targeted by this library.
using SystemId = std::array<Byte, 6>;

} // namespace isis::security
