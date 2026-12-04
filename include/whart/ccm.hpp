#pragma once

#include "whart/types.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace whart {

/// Constant-time comparison for authentication tags.
bool constant_time_equal(const std::uint8_t* lhs, const std::uint8_t* rhs,
                         std::size_t length);

/// AES-CCM* authenticated encryption with a 13-byte nonce (L = 2).
/// \param mic_len tag length in bytes; WirelessHART uses 4, RFC 3610 vectors
///        use 8 and are supported for interoperability testing.
bool ccm_star_encrypt(const Aes128Block& aes, const Key& key,
                      const Nonce& nonce, ByteView aad, ByteView plaintext,
                      std::size_t mic_len, std::vector<std::uint8_t>& ciphertext,
                      std::array<std::uint8_t, 16>& mic);

/// Verify and decrypt AES-CCM*.  On MIC failure \p plaintext is cleared and
/// the function returns false.
bool ccm_star_decrypt(const Aes128Block& aes, const Key& key,
                      const Nonce& nonce, ByteView aad,
                      ByteView ciphertext, const std::uint8_t* mic,
                      std::size_t mic_len,
                      std::vector<std::uint8_t>& plaintext);

SecurityDomain domain_for_key_type(KeyType key_type);

/// Build the 13-byte CCM* nonce for WirelessHART.
///
/// Byte 0 carries the domain and address-form flags.  Bytes 1..5 carry the
/// 40-bit ASN in big-endian order.  Bytes 6..12 carry a domain-specific
/// address prefix: network-wide for Broadcast, source-identity for Join,
/// endpoint-pair for Session.
Nonce build_nonce(SecurityDomain domain, std::uint64_t asn,
                  std::uint16_t network_id, const Address& dst,
                  const Address& src);

}  // namespace whart
