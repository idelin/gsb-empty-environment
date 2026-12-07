#pragma once

#include <cstdint>
#include <vector>

#include "tetra_aie/key_store.hpp"
#include "tetra_aie/types.hpp"

namespace testutil {

// Builds a provision KMM PDU activating at the given frame boundary.
inline std::vector<std::uint8_t>
makeProvisionPdu(tetra::KeyType type, std::uint8_t number, std::uint16_t hn,
                 std::uint8_t mn, std::uint8_t fn, std::uint8_t key_seed) {
  std::vector<std::uint8_t> pdu(tetra::kKmmHeaderLen + 32);
  pdu[0] = tetra::kKmmProvision;
  pdu[1] = static_cast<std::uint8_t>(type);
  pdu[2] = number;
  pdu[3] = static_cast<std::uint8_t>(hn >> 8);
  pdu[4] = static_cast<std::uint8_t>(hn & 0xff);
  pdu[5] = mn;
  pdu[6] = fn;
  pdu[7] = 32;
  for (std::size_t i = 0; i < 32; ++i) {
    pdu[tetra::kKmmHeaderLen + i] =
        static_cast<std::uint8_t>(key_seed + i * 13);
  }
  return pdu;
}

inline std::vector<std::uint8_t> makeRevokePdu(tetra::KeyType type,
                                               std::uint8_t number) {
  std::vector<std::uint8_t> pdu(tetra::kKmmHeaderLen, 0);
  pdu[0] = tetra::kKmmRevoke;
  pdu[1] = static_cast<std::uint8_t>(type);
  pdu[2] = number;
  return pdu;
}

} // namespace testutil
