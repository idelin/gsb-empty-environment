#include "ciplus/sac.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace ciplus::sac {
namespace {

const crypto::Block kZeroIv{};
constexpr std::size_t kHeaderSize = 7;
constexpr std::size_t kMacSize = 16;
constexpr std::size_t kBlockSize = 16;

bool same_header(const Header& lhs, const Header& rhs) noexcept {
  return lhs.message_counter == rhs.message_counter &&
         lhs.protocol_version == rhs.protocol_version &&
         lhs.payload_len == rhs.payload_len;
}

}  // namespace

Status encode_header(const Header& header, Bytes& output) {
  output.clear();
  if (header.protocol_version > 0x0FU) {
    return Status(Error::invalid_argument);
  }
  Bytes encoded;
  encoded.reserve(kHeaderSize);
  encoded.push_back(
      static_cast<std::uint8_t>(header.message_counter >> 24U));
  encoded.push_back(
      static_cast<std::uint8_t>(header.message_counter >> 16U));
  encoded.push_back(
      static_cast<std::uint8_t>(header.message_counter >> 8U));
  encoded.push_back(static_cast<std::uint8_t>(header.message_counter));
  encoded.push_back(static_cast<std::uint8_t>(
      (header_version << 4U) | header.protocol_version));
  encoded.push_back(static_cast<std::uint8_t>(header.payload_len >> 8U));
  encoded.push_back(static_cast<std::uint8_t>(header.payload_len & 0xFFU));
  output.swap(encoded);
  return Status::ok();
}

Status decode_header(const std::uint8_t* data, std::size_t size,
                     Header& output) {
  output = {};
  if (data == nullptr) {
    return Status(Error::invalid_argument);
  }
  if (size < kHeaderSize) {
    return Status(Error::truncated_input);
  }
  if (size > kHeaderSize) {
    return Status(Error::trailing_bytes);
  }
  const std::uint8_t version_byte = data[4];
  if ((version_byte >> 4U) != header_version) {
    return Status(Error::invalid_sac_frame);
  }
  Header parsed;
  parsed.message_counter =
      (static_cast<std::uint32_t>(data[0]) << 24U) |
      (static_cast<std::uint32_t>(data[1]) << 16U) |
      (static_cast<std::uint32_t>(data[2]) << 8U) |
      static_cast<std::uint32_t>(data[3]);
  parsed.protocol_version = static_cast<std::uint8_t>(version_byte & 0x0FU);
  parsed.payload_len = static_cast<std::uint16_t>(
      (static_cast<std::uint16_t>(data[5]) << 8U) |
      static_cast<std::uint16_t>(data[6]));
  output = parsed;
  return Status::ok();
}

Status derive_keys(const Bytes& ks, const Bytes& akh,
                   const crypto::Block& n_host, const crypto::Block& n_cicam,
                   crypto::DerivedKeys& output) {
  return crypto::derive_sac_keys(ks, akh, n_host, n_cicam, output);
}

Status seal_frame(const crypto::DerivedKeys& keys, std::uint32_t counter,
                  std::uint8_t protocol_version, const Bytes& payload,
                  Bytes& frame) {
  frame.clear();
  if (payload.size() > max_payload_length) {
    return Status(Error::length_overflow);
  }
  if (protocol_version > 0x0FU) {
    return Status(Error::invalid_argument);
  }

  Header header;
  header.message_counter = counter;
  header.protocol_version = protocol_version;
  header.payload_len = static_cast<std::uint16_t>(payload.size());
  Bytes header_bytes;
  Status status = encode_header(header, header_bytes);
  if (!status) {
    return status;
  }

  Bytes plaintext;
  plaintext.reserve(kHeaderSize + payload.size() + kBlockSize);
  plaintext.insert(plaintext.end(), header_bytes.begin(), header_bytes.end());
  plaintext.insert(plaintext.end(), payload.begin(), payload.end());
  plaintext.push_back(0x80U);
  while (plaintext.size() % kBlockSize != 0) {
    plaintext.push_back(0x00U);
  }

  Bytes ciphertext;
  status = crypto::aes128_cbc_encrypt(
      keys.sek, kZeroIv, plaintext.data(), plaintext.size(), ciphertext);
  crypto::secure_zero(plaintext);
  if (!status) {
    crypto::secure_zero(ciphertext);
    return status;
  }

  Bytes authenticated;
  authenticated.reserve(header_bytes.size() + ciphertext.size());
  authenticated.insert(authenticated.end(), header_bytes.begin(),
                       header_bytes.end());
  authenticated.insert(authenticated.end(), ciphertext.begin(),
                       ciphertext.end());
  const crypto::Block tag = crypto::aes128_cmac(
      keys.sak, authenticated.data(), authenticated.size());

  Bytes encoded;
  encoded.reserve(authenticated.size() + tag.size());
  encoded.insert(encoded.end(), authenticated.begin(), authenticated.end());
  encoded.insert(encoded.end(), tag.begin(), tag.end());
  frame.swap(encoded);

  crypto::secure_zero(plaintext);
  crypto::secure_zero(authenticated);
  crypto::secure_zero(ciphertext);
  return Status::ok();
}

Status open_frame(const crypto::DerivedKeys& keys, const std::uint8_t* data,
                  std::size_t size, std::uint8_t minimum_protocol_version,
                  std::uint32_t& counter, std::uint8_t& protocol_version,
                  Bytes& payload) {
  payload.clear();
  counter = 0;
  protocol_version = 0;
  if (data == nullptr) {
    return Status(Error::invalid_argument);
  }
  if (size < kHeaderSize + kBlockSize + kMacSize) {
    return Status(Error::invalid_sac_frame);
  }

  Header header;
  Status status = decode_header(data, kHeaderSize, header);
  if (!status) {
    return status;
  }
  const std::size_t ciphertext_size = size - kHeaderSize - kMacSize;
  if (ciphertext_size % kBlockSize != 0 || ciphertext_size == 0) {
    return Status(Error::invalid_sac_frame);
  }

  const std::size_t authenticated_size = size - kMacSize;
  const crypto::Block expected = crypto::aes128_cmac(
      keys.sak, data, authenticated_size);
  if (!crypto::constant_time_equal(expected.data(), data + authenticated_size,
                                   kMacSize)) {
    return Status(Error::authentication_failed);
  }

  if (header.protocol_version < minimum_protocol_version) {
    return Status(Error::protocol_downgrade);
  }

  Bytes ciphertext(data + kHeaderSize, data + authenticated_size);
  Bytes plaintext;
  status = crypto::aes128_cbc_decrypt(keys.sek, kZeroIv, ciphertext.data(),
                                      ciphertext.size(), plaintext);
  crypto::secure_zero(ciphertext);
  if (!status) {
    return status;
  }

  std::size_t content_end = plaintext.size();
  while (content_end > 0 && plaintext[content_end - 1] == 0x00U) {
    --content_end;
  }
  if (content_end == 0 || plaintext[content_end - 1] != 0x80U) {
    crypto::secure_zero(plaintext);
    return Status(Error::invalid_padding);
  }
  --content_end;
  if (content_end < kHeaderSize) {
    crypto::secure_zero(plaintext);
    return Status(Error::invalid_padding);
  }

  Header inner_header;
  status = decode_header(plaintext.data(), kHeaderSize, inner_header);
  if (!status || !same_header(header, inner_header)) {
    crypto::secure_zero(plaintext);
    return Status(status ? Error::invalid_sac_frame : status.code);
  }
  const std::size_t protected_size = content_end - kHeaderSize;
  if (protected_size != header.payload_len) {
    crypto::secure_zero(plaintext);
    return Status(Error::invalid_sac_frame);
  }

  Bytes recovered(plaintext.begin() + static_cast<std::ptrdiff_t>(kHeaderSize),
                  plaintext.begin() +
                      static_cast<std::ptrdiff_t>(content_end));
  counter = header.message_counter;
  protocol_version = header.protocol_version;
  payload.swap(recovered);
  crypto::secure_zero(plaintext);
  return Status::ok();
}

Status open_frame(const crypto::DerivedKeys& keys, const Bytes& frame,
                  std::uint8_t minimum_protocol_version,
                  std::uint32_t& counter, std::uint8_t& protocol_version,
                  Bytes& payload) {
  return open_frame(keys, frame.data(), frame.size(), minimum_protocol_version,
                    counter, protocol_version, payload);
}

}  // namespace ciplus::sac
