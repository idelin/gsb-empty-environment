#pragma once

#include <cstdint>
#include <tuple>

namespace tetra {

// Direction of the radio link for a given slot.
enum class Direction : std::uint8_t {
  Uplink = 0,
  Downlink = 1,
};

// TETRA air-interface encryption classes (ETSI EN 300 392-7).
enum class SecurityClass : std::uint8_t {
  Clear = 0,  // Class 1: no encryption
  Class2 = 2, // Class 2: static cipher key (SCK)
  Class3 = 3, // Class 3: derived/group/common cipher keys (DCK/GCK/CCK)
};

// Key material categories tracked by the key state machine.
enum class KeyType : std::uint8_t {
  None = 0,
  SCK = 1, // static cipher key, identified by SCKN
  DCK = 2, // derived cipher key (Class 3, individually addressed)
  GCK = 3, // group cipher key, identified by GCKN
  CCK = 4, // common cipher key (cell wide, modifies DCK/GCK)
};

// Slot address on the TDMA frame structure. HN/MN/FN/SN together with the
// direction bit uniquely identify a slot and drive IV derivation.
struct SlotAddress {
  std::uint16_t hn = 0; // hyperframe number
  std::uint8_t mn = 0;  // multiframe number
  std::uint8_t fn = 0;  // frame number
  std::uint8_t sn = 0;  // timeslot number
  Direction dir = Direction::Uplink;

  friend bool operator<(const SlotAddress& a, const SlotAddress& b) {
    return std::tie(a.hn, a.mn, a.fn, a.sn, a.dir) <
           std::tie(b.hn, b.mn, b.fn, b.sn, b.dir);
  }
  friend bool operator==(const SlotAddress& a, const SlotAddress& b) {
    return !(a < b) && !(b < a);
  }
  friend bool operator<=(const SlotAddress& a, const SlotAddress& b) {
    return !(b < a);
  }
};

} // namespace tetra
