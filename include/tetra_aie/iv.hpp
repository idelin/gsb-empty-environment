#pragma once

#include <array>
#include <cstdint>

#include "tetra_aie/types.hpp"

namespace tetra {

// Derives the unique 128-bit slot initialisation vector from the TDMA slot
// address. The IV is a deterministic function of
//   HN (16 bit, big endian) || MN (8 bit) || FN (8 bit) || SN (8 bit) ||
//   direction bit
// so every (hyperframe, multiframe, frame, slot, direction) tuple maps to a
// distinct IV, and uplink/downlink slots never share keystream.
std::array<std::uint8_t, 16> deriveSlotIv(const SlotAddress& slot);

} // namespace tetra
