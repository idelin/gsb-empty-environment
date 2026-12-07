#include "tetra_aie/iv.hpp"

#include "tetra_aie/sha256.hpp"

namespace tetra {

std::array<std::uint8_t, 16> deriveSlotIv(const SlotAddress& slot) {
  // Domain-separated, big-endian encoding of the full slot address.
  static constexpr char kDomain[] = "TETRA-AIE-SLOT-IV";
  std::uint8_t input[sizeof(kDomain) - 1 + 6];
  std::size_t pos = 0;
  for (std::size_t i = 0; i < sizeof(kDomain) - 1; ++i) {
    input[pos++] = static_cast<std::uint8_t>(kDomain[i]);
  }
  input[pos++] = static_cast<std::uint8_t>(slot.hn >> 8);
  input[pos++] = static_cast<std::uint8_t>(slot.hn & 0xff);
  input[pos++] = slot.mn;
  input[pos++] = slot.fn;
  input[pos++] = slot.sn;
  input[pos++] = slot.dir == Direction::Downlink ? 0x01 : 0x00;

  const auto digest = sha256(input, pos);
  std::array<std::uint8_t, 16> iv{};
  for (std::size_t i = 0; i < iv.size(); ++i) {
    iv[i] = digest[i];
  }
  return iv;
}

} // namespace tetra
