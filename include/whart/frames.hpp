#pragma once

#include "whart/ccm.hpp"
#include "whart/types.hpp"

#include <cstdint>
#include <vector>

namespace whart {

struct DlpduFrame {
  std::uint8_t specifier = 0;
  DlpduType type = DlpduType::Data;
  std::uint8_t priority = 0;
  bool secured = false;
  std::uint64_t asn = 0;
  std::uint16_t network_id = 0;
  Address dst;
  Address src;
  std::uint8_t security_control = 0;
  KeyType key_type = KeyType::Reserved;
  Mic mic{};
  /// Ciphertext when returned by parse_dlpdu; plaintext after verification.
  std::vector<std::uint8_t> payload;
};

struct NpduFrame {
  std::uint8_t control = 0;
  std::uint8_t ttl = 0;
  std::uint16_t asn_lsb = 0;
  bool secured = false;
  bool has_route = false;
  Address dst;
  Address src;
  std::vector<std::uint16_t> route;
  std::uint8_t security_control = 0;
  KeyType key_type = KeyType::Reserved;
  Mic mic{};
  /// Ciphertext when returned by parse_npdu; plaintext after verification.
  std::vector<std::uint8_t> payload;
};

Status parse_dlpdu(ByteView raw, DlpduFrame& out);
Status parse_npdu(ByteView raw, NpduFrame& out);

std::vector<std::uint8_t> dlpdu_aad(const DlpduFrame& frame);
std::vector<std::uint8_t> npdu_aad(const NpduFrame& frame,
                                     std::uint16_t network_id);

bool route_has_loop(const NpduFrame& frame);

struct DlpduSpec {
  DlpduType type = DlpduType::Data;
  std::uint64_t asn = 0;
  std::uint16_t network_id = 0;
  Address dst;
  Address src;
  std::uint8_t priority = 0;
  bool secured = true;
  KeyType key_type = KeyType::Session;
  std::vector<std::uint8_t> payload;
};

struct NpduSpec {
  std::uint8_t ttl = 64;
  /// Wire value stored in the NPDU header.  Callers normally pass the low
  /// 16 bits of the outer ASN; the codec deliberately does not fix this up so
  /// mismatch detection can be exercised with authentic NPDU MICs.
  std::uint16_t asn_lsb = 0;
  Address dst;
  Address src;
  std::vector<std::uint16_t> route;
  bool secured = true;
  KeyType key_type = KeyType::Session;
  std::vector<std::uint8_t> payload;
};

Status encode_dlpdu(const Aes128Block& aes, const Key& key,
                    const DlpduSpec& spec, std::vector<std::uint8_t>& out);

Status encode_npdu(const Aes128Block& aes, const Key& key,
                   std::uint64_t full_asn, std::uint16_t network_id,
                   const NpduSpec& spec, std::vector<std::uint8_t>& out);

}  // namespace whart
