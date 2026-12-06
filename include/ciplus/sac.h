#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "ciplus/crypto.h"
#include "ciplus/error.h"

namespace ciplus::sac {

using Bytes = std::vector<std::uint8_t>;

inline constexpr std::uint8_t header_version = 0x1;
inline constexpr std::uint16_t max_payload_length = 0xFFFF;

struct Header {
  std::uint32_t message_counter = 0;
  std::uint8_t protocol_version = 1;
  std::uint16_t payload_len = 0;
};

Status encode_header(const Header& header, Bytes& output);
Status decode_header(const std::uint8_t* data, std::size_t size,
                     Header& output);

Status derive_keys(const Bytes& ks, const Bytes& akh,
                   const crypto::Block& n_host, const crypto::Block& n_cicam,
                   crypto::DerivedKeys& output);

// Wire format: authenticated 7-byte header || AES-128-CBC ciphertext ||
// 16-byte AES-128-CMAC. The CBC plaintext repeats the header, carries the
// protected payload and uses ISO/IEC 7816-4 0x80 padding. The IV is zero.
Status seal_frame(const crypto::DerivedKeys& keys, std::uint32_t counter,
                  std::uint8_t protocol_version, const Bytes& payload,
                  Bytes& frame);

// The CMAC is verified before any decryption or padding inspection. Payload is
// only written on complete success. The minimum protocol version is checked
// after successful authentication.
Status open_frame(const crypto::DerivedKeys& keys, const std::uint8_t* data,
                  std::size_t size, std::uint8_t minimum_protocol_version,
                  std::uint32_t& counter, std::uint8_t& protocol_version,
                  Bytes& payload);
Status open_frame(const crypto::DerivedKeys& keys, const Bytes& frame,
                  std::uint8_t minimum_protocol_version,
                  std::uint32_t& counter, std::uint8_t& protocol_version,
                  Bytes& payload);

}  // namespace ciplus::sac
