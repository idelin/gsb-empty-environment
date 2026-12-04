#include "whart/ccm.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace whart {
namespace {

using Block = std::array<std::uint8_t, 16>;

Block aes_encrypt(const Aes128Block& aes, const Key& key, const Block& input) {
  Block output{};
  aes(key, input, output);
  return output;
}

Block xor_block(const Block& lhs, const Block& rhs) {
  Block out{};
  for (std::size_t i = 0; i < out.size(); ++i) {
    out[i] = static_cast<std::uint8_t>(lhs[i] ^ rhs[i]);
  }
  return out;
}

Block cbc_mac_step(const Aes128Block& aes, const Key& key, const Block& state,
                   const std::uint8_t* block_bytes) {
  Block block{};
  std::memcpy(block.data(), block_bytes, block.size());
  return aes_encrypt(aes, key, xor_block(state, block));
}

/// Write big-endian encoding of the low \p length bytes of \p value.
void append_low_bytes(std::uint8_t* out, std::uint64_t value,
                      std::size_t length) {
  for (std::size_t i = 0; i < length; ++i) {
    const std::size_t shift = 8 * (length - 1 - i);
    out[i] = static_cast<std::uint8_t>((value >> shift) & 0xFFU);
  }
}

void write_address_tag3(std::uint8_t* out, const Address& address) {
  if (address.long_form) {
    append_low_bytes(out, address.eui, 3);
  } else {
    out[0] = static_cast<std::uint8_t>((address.nickname >> 8) & 0xFFU);
    out[1] = static_cast<std::uint8_t>(address.nickname & 0xFFU);
    out[2] = 0;
  }
}

std::vector<std::uint8_t> encode_aad(ByteView aad) {
  std::vector<std::uint8_t> encoded;
  encoded.reserve(aad.size + 6 + 16);

  if (aad.size < 0xFF00U) {
    encoded.push_back(static_cast<std::uint8_t>((aad.size >> 8) & 0xFFU));
    encoded.push_back(static_cast<std::uint8_t>(aad.size & 0xFFU));
  } else {
    // CCM encodes large AAD lengths as 0xFFFE followed by a 32-bit length.
    encoded.push_back(0xFFU);
    encoded.push_back(0xFEU);
    encoded.push_back(static_cast<std::uint8_t>((aad.size >> 24) & 0xFFU));
    encoded.push_back(static_cast<std::uint8_t>((aad.size >> 16) & 0xFFU));
    encoded.push_back(static_cast<std::uint8_t>((aad.size >> 8) & 0xFFU));
    encoded.push_back(static_cast<std::uint8_t>(aad.size & 0xFFU));
  }

  if (!aad.empty()) {
    encoded.insert(encoded.end(), aad.data, aad.data + aad.size);
  }
  while ((encoded.size() % 16U) != 0U) {
    encoded.push_back(0);
  }
  return encoded;
}

bool compute_tag(const Aes128Block& aes, const Key& key, const Nonce& nonce,
                 ByteView aad, const std::uint8_t* message,
                 std::size_t message_length, std::size_t mic_len,
                 Block& tag) {
  if (message_length > 0xFFFFU || mic_len < 4 || mic_len > 16 ||
      (mic_len % 2) != 0) {
    return false;
  }

  Block b0{};
  std::uint8_t flags = 0;
  if (!aad.empty()) {
    flags |= 0x40U;
  }
  flags |= static_cast<std::uint8_t>(((mic_len - 2U) / 2U) << 3);
  flags |= 0x01U;  // L - 1 with L = 2
  b0[0] = flags;
  std::memcpy(b0.data() + 1, nonce.data(), nonce.size());
  b0[14] = static_cast<std::uint8_t>((message_length >> 8) & 0xFFU);
  b0[15] = static_cast<std::uint8_t>(message_length & 0xFFU);

  Block state = aes_encrypt(aes, key, b0);

  if (!aad.empty()) {
    const std::vector<std::uint8_t> encoded_aad = encode_aad(aad);
    for (std::size_t offset = 0; offset < encoded_aad.size(); offset += 16) {
      state = cbc_mac_step(aes, key, state, encoded_aad.data() + offset);
    }
  }

  for (std::size_t offset = 0; offset < message_length; offset += 16) {
    Block block{};
    const std::size_t remaining = message_length - offset;
    const std::size_t count = std::min<std::size_t>(16, remaining);
    std::memcpy(block.data(), message + offset, count);
    state = aes_encrypt(aes, key, xor_block(state, block));
  }

  tag = state;
  return true;
}

Block counter_block(const Nonce& nonce, std::uint32_t counter) {
  Block block{};
  block[0] = 0x01U;  // L - 1
  std::memcpy(block.data() + 1, nonce.data(), nonce.size());
  block[14] = static_cast<std::uint8_t>((counter >> 8) & 0xFFU);
  block[15] = static_cast<std::uint8_t>(counter & 0xFFU);
  return block;
}

}  // namespace

bool constant_time_equal(const std::uint8_t* lhs, const std::uint8_t* rhs,
                         std::size_t length) {
  if (lhs == nullptr || rhs == nullptr) {
    return length == 0;
  }
  volatile std::uint8_t diff = 0;
  for (std::size_t i = 0; i < length; ++i) {
    diff = static_cast<std::uint8_t>(diff | (lhs[i] ^ rhs[i]));
  }
  return diff == 0;
}

bool ccm_star_encrypt(const Aes128Block& aes, const Key& key,
                      const Nonce& nonce, ByteView aad, ByteView plaintext,
                      std::size_t mic_len,
                      std::vector<std::uint8_t>& ciphertext,
                      std::array<std::uint8_t, 16>& mic) {
  ciphertext.clear();
  mic.fill(0);
  if (!aes || plaintext.size > 0xFFFFU || mic_len < 4 || mic_len > 16 ||
      (mic_len % 2) != 0) {
    return false;
  }

  Block tag{};
  if (!compute_tag(aes, key, nonce, aad, plaintext.data, plaintext.size,
                   mic_len, tag)) {
    return false;
  }

  ciphertext.resize(plaintext.size);
  const std::size_t blocks = (plaintext.size + 15U) / 16U;
  for (std::size_t block_index = 0; block_index < blocks; ++block_index) {
    const Block stream =
        aes_encrypt(aes, key, counter_block(nonce, static_cast<std::uint32_t>(block_index + 1)));
    const std::size_t offset = block_index * 16U;
    const std::size_t count = std::min<std::size_t>(16, plaintext.size - offset);
    for (std::size_t i = 0; i < count; ++i) {
      ciphertext[offset + i] =
          static_cast<std::uint8_t>(plaintext.data[offset + i] ^ stream[i]);
    }
  }

  const Block s0 = aes_encrypt(aes, key, counter_block(nonce, 0));
  mic.fill(0);
  for (std::size_t i = 0; i < mic_len; ++i) {
    mic[i] = static_cast<std::uint8_t>(tag[i] ^ s0[i]);
  }
  return true;
}

bool ccm_star_decrypt(const Aes128Block& aes, const Key& key,
                      const Nonce& nonce, ByteView aad,
                      ByteView ciphertext, const std::uint8_t* mic,
                      std::size_t mic_len,
                      std::vector<std::uint8_t>& plaintext) {
  plaintext.clear();
  if (!aes || mic == nullptr || ciphertext.size > 0xFFFFU || mic_len < 4 ||
      mic_len > 16 || (mic_len % 2) != 0) {
    return false;
  }

  std::vector<std::uint8_t> candidate(ciphertext.size);
  const std::size_t blocks = (ciphertext.size + 15U) / 16U;
  for (std::size_t block_index = 0; block_index < blocks; ++block_index) {
    const Block stream =
        aes_encrypt(aes, key, counter_block(nonce, static_cast<std::uint32_t>(block_index + 1)));
    const std::size_t offset = block_index * 16U;
    const std::size_t count = std::min<std::size_t>(16, ciphertext.size - offset);
    for (std::size_t i = 0; i < count; ++i) {
      candidate[offset + i] =
          static_cast<std::uint8_t>(ciphertext.data[offset + i] ^ stream[i]);
    }
  }

  Block tag{};
  if (!compute_tag(aes, key, nonce, aad, candidate.data(), candidate.size(),
                   mic_len, tag)) {
    return false;
  }

  const Block s0 = aes_encrypt(aes, key, counter_block(nonce, 0));
  std::uint8_t expected[16]{};
  for (std::size_t i = 0; i < mic_len; ++i) {
    expected[i] = static_cast<std::uint8_t>(tag[i] ^ s0[i]);
  }

  if (!constant_time_equal(expected, mic, mic_len)) {
    return false;
  }

  plaintext = std::move(candidate);
  return true;
}

SecurityDomain domain_for_key_type(KeyType key_type) {
  switch (key_type) {
    case KeyType::Join:
      return SecurityDomain::Join;
    case KeyType::Network:
      return SecurityDomain::Broadcast;
    case KeyType::Session:
      return SecurityDomain::Session;
    case KeyType::Reserved:
      break;
  }
  return SecurityDomain::Broadcast;
}

Nonce build_nonce(SecurityDomain domain, std::uint64_t asn,
                  std::uint16_t network_id, const Address& dst,
                  const Address& src) {
  Nonce nonce{};
  nonce[0] = static_cast<std::uint8_t>(domain) & 0x03U;
  if (dst.long_form) {
    nonce[0] |= 0x04U;
  }
  if (src.long_form) {
    nonce[0] |= 0x08U;
  }

  const std::uint64_t asn40 = asn & kAsnMask;
  for (std::size_t i = 0; i < 5; ++i) {
    const std::size_t shift = 8 * (4 - i);
    nonce[1 + i] = static_cast<std::uint8_t>((asn40 >> shift) & 0xFFU);
  }

  switch (domain) {
    case SecurityDomain::Broadcast:
      nonce[6] = static_cast<std::uint8_t>((network_id >> 8) & 0xFFU);
      nonce[7] = static_cast<std::uint8_t>(network_id & 0xFFU);
      nonce[8] = 0xFFU;
      nonce[9] = 0xFFU;
      nonce[10] = 0;
      nonce[11] = 0;
      nonce[12] = 0;
      break;

    case SecurityDomain::Join:
      if (src.long_form) {
        append_low_bytes(nonce.data() + 6, src.eui, 7);
      } else {
        nonce[6] = static_cast<std::uint8_t>((network_id >> 8) & 0xFFU);
        nonce[7] = static_cast<std::uint8_t>(network_id & 0xFFU);
        nonce[8] = static_cast<std::uint8_t>((src.nickname >> 8) & 0xFFU);
        nonce[9] = static_cast<std::uint8_t>(src.nickname & 0xFFU);
      }
      break;

    case SecurityDomain::Session:
      if (src.long_form && dst.long_form) {
        append_low_bytes(nonce.data() + 6, src.eui, 4);
        append_low_bytes(nonce.data() + 10, dst.eui, 3);
      } else {
        write_address_tag3(nonce.data() + 6, src);
        write_address_tag3(nonce.data() + 9, dst);
        nonce[12] = 0;
      }
      break;
  }
  return nonce;
}

}  // namespace whart
