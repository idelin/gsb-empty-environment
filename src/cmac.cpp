#include "dukpt_aes/cmac.hpp"

#include "dukpt_aes/aes.hpp"
#include "dukpt_aes/error.hpp"

#include <algorithm>
#include <array>
#include <cstring>

namespace dukpt {

namespace {

void left_shift_one(std::array<Byte, 16>& block) {
  Byte carry = 0;
  for (int i = 15; i >= 0; --i) {
    const Byte next_carry = static_cast<Byte>(block[i] >> 7);
    block[i] = static_cast<Byte>((block[i] << 1) | carry);
    carry = next_carry;
  }
}

Bytes generate_subkey(const Aes& cipher) {
  std::array<Byte, 16> zero{};
  std::array<Byte, 16> subkey{};
  cipher.encrypt_block(zero.data(), subkey.data());

  const Byte msb = static_cast<Byte>(subkey[0] >> 7);
  left_shift_one(subkey);
  if (msb != 0) subkey[15] ^= 0x87;
  return Bytes(subkey.begin(), subkey.end());
}

}  // namespace

Bytes aes_cmac(ByteView key, ByteView message) {
  return aes_cmac(key, message, Aes::BLOCK_SIZE);
}

Bytes aes_cmac(ByteView key, ByteView message, std::size_t tag_length) {
  if (tag_length == 0 || tag_length > Aes::BLOCK_SIZE) {
    throw DukptError(ErrorCode::InvalidArgument, "CMAC tag length must be between 1 and 16");
  }

  Aes cipher(key);
  const Bytes subkey_one = generate_subkey(cipher);

  Bytes subkey_two = subkey_one;
  const Byte msb = static_cast<Byte>(subkey_two[0] >> 7);
  std::array<Byte, 16> shifted{};
  std::memcpy(shifted.data(), subkey_two.data(), 16);
  left_shift_one(shifted);
  if (msb != 0) shifted[15] ^= 0x87;
  subkey_two.assign(shifted.begin(), shifted.end());

  std::array<Byte, 16> mac{};
  std::array<Byte, 16> last_block{};
  const std::size_t full_blocks = message.size() / Aes::BLOCK_SIZE;
  const std::size_t remainder = message.size() % Aes::BLOCK_SIZE;

  if (!message.empty() && remainder == 0) {
    const Byte* final_block = message.data() + (full_blocks - 1) * 16;
    for (std::size_t i = 0; i < 16; ++i) last_block[i] = final_block[i] ^ subkey_one[i];
  } else {
    const Byte* final_block = message.data() + full_blocks * 16;
    for (std::size_t i = 0; i < remainder; ++i) last_block[i] = final_block[i];
    last_block[remainder] = 0x80;
    for (std::size_t i = 0; i < 16; ++i) last_block[i] ^= subkey_two[i];
  }
  const std::size_t processed_blocks = (!message.empty() && remainder == 0)
                                           ? full_blocks - 1
                                           : full_blocks;
  for (std::size_t block = 0; block < processed_blocks; ++block) {
    std::array<Byte, 16> input{};
    const Byte* current = message.data() + block * 16;
    for (std::size_t i = 0; i < 16; ++i) input[i] = mac[i] ^ current[i];
    cipher.encrypt_block(input.data(), mac.data());
  }

  std::array<Byte, 16> final_input{};
  for (std::size_t i = 0; i < 16; ++i) final_input[i] = mac[i] ^ last_block[i];
  cipher.encrypt_block(final_input.data(), mac.data());

  return Bytes(mac.begin(), mac.begin() + static_cast<std::ptrdiff_t>(tag_length));
}

bool aes_cmac_verify(ByteView key, ByteView message, ByteView tag) {
  if (tag.size() == 0 || tag.size() > Aes::BLOCK_SIZE) return false;
  const Bytes expected = aes_cmac(key, message, tag.size());
  return constant_time_equal(ByteView(expected), tag);
}

}  // namespace dukpt
