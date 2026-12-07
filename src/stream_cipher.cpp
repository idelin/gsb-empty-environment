#include "tetra_aie/stream_cipher.hpp"

#include "tetra_aie/sha256.hpp"

namespace tetra {

std::vector<std::uint8_t>
applyStreamCipher(const std::array<std::uint8_t, 32>& key,
                  const std::array<std::uint8_t, 16>& iv,
                  const std::vector<std::uint8_t>& input) {
  std::vector<std::uint8_t> output(input.size());
  std::uint32_t counter = 0;
  std::size_t offset = 0;
  while (offset < input.size()) {
    Sha256 ctx;
    ctx.update(key.data(), key.size());
    ctx.update(iv.data(), iv.size());
    const std::uint8_t ctr_bytes[4] = {
        static_cast<std::uint8_t>(counter >> 24),
        static_cast<std::uint8_t>(counter >> 16),
        static_cast<std::uint8_t>(counter >> 8),
        static_cast<std::uint8_t>(counter)};
    ctx.update(ctr_bytes, sizeof(ctr_bytes));
    const auto block = ctx.final();
    ++counter;
    const std::size_t take =
        (input.size() - offset < block.size()) ? input.size() - offset
                                               : block.size();
    for (std::size_t i = 0; i < take; ++i) {
      output[offset + i] = input[offset + i] ^ block[i];
    }
    offset += take;
  }
  return output;
}

} // namespace tetra
