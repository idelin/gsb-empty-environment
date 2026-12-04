// SPDX-License-Identifier: MIT
//
// Test-only Zigbee frame factory. It builds NWK/APS frames through the
// library's own ccm_star_seal() and the header-only reference AES-128,
// so generated frames are guaranteed to follow the same wire conventions
// the auditor implements. Attack knobs allow precise mutation.

#pragma once

#include "zigbee_audit/soft_aes128.hpp"
#include "zigbee_audit/zigbee_audit.hpp"

#include <stdexcept>
#include <memory>
#include <string>
#include <vector>

namespace zigbee_audit::test_support {

using zigbee_audit::AesProvider;
using zigbee_audit::AuxHeader;
using zigbee_audit::Ieee64;
using zigbee_audit::Key128;
using zigbee_audit::KeyIdentifier;
using zigbee_audit::KsnRule;
using zigbee_audit::Status;
using zigbee_audit::ccm_star_seal;
using zigbee_audit::apply_effective_level;
using zigbee_audit::ieee_from_u64;
using zigbee_audit::le_write_u16;
using zigbee_audit::le_write_u32;
using zigbee_audit::mic_length_for_level;
using zigbee_audit::soft_aes::make_provider;

inline Key128 key_from_hex(const std::string& hex) {
  if (hex.size() != 2 * kAesKeyLen) {
    throw std::runtime_error("key_from_hex expects exactly 32 hex characters");
  }
  Key128 key{};
  for (std::size_t i = 0; i < key.size(); ++i) {
    key[i] = static_cast<std::uint8_t>(
        std::stoi(hex.substr(2 * i, 2), nullptr, 16));
  }
  return key;
}

inline std::vector<std::uint8_t> bytes_from_hex(const std::string& hex) {
  std::vector<std::uint8_t> out;
  out.reserve(hex.size() / 2);
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
    out.push_back(static_cast<std::uint8_t>(
        std::stoi(hex.substr(i, 2), nullptr, 16)));
  }
  return out;
}

inline std::string bytes_to_hex(const std::vector<std::uint8_t>& data) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  out.resize(data.size() * 2);
  for (std::size_t i = 0; i < data.size(); ++i) {
    out[2 * i] = digits[(data[i] >> 4) & 0x0F];
    out[2 * i + 1] = digits[data[i] & 0x0F];
  }
  return out;
}

struct AuxSpec {
  std::uint8_t level = 5;
  KeyIdentifier key_id = KeyIdentifier::NetworkKey;
  bool ext_nonce = true;
  Ieee64 ieee{};
  std::uint32_t frame_counter = 0;
  KsnRule ksn_rule = KsnRule::Auto;
  bool force_ksn = false;
  std::uint8_t ksn = 0;
  int wire_level_override = -1; // >=0 replaces the low 3 wire level bits
};

inline std::vector<std::uint8_t> build_aux_header(const AuxSpec& spec) {
  const std::uint8_t level = spec.wire_level_override >= 0
                                 ? static_cast<std::uint8_t>(
                                       spec.wire_level_override & 0x07)
                                 : static_cast<std::uint8_t>(spec.level & 0x07);
  const std::uint8_t sec_control = static_cast<std::uint8_t>(
      (level & 0x07u) |
      ((static_cast<std::uint8_t>(spec.key_id) & 0x03u) << 3) |
      (spec.ext_nonce ? 0x20u : 0x00u));

  std::vector<std::uint8_t> header;
  header.push_back(sec_control);
  std::uint8_t fc_bytes[4];
  le_write_u32(fc_bytes, spec.frame_counter);
  header.insert(header.end(), fc_bytes, fc_bytes + 4);
  if (spec.ext_nonce) {
    header.insert(header.end(), spec.ieee.begin(), spec.ieee.end());
  }
  const bool write_ksn =
      spec.force_ksn || spec.ksn_rule == KsnRule::Always ||
      (spec.ksn_rule == KsnRule::Auto &&
       spec.key_id == KeyIdentifier::NetworkKey);
  if (write_ksn) header.push_back(spec.ksn);
  return header;
}

// Seal `plaintext` with CCM*; returns protected bytes (ciphertext + MIC).
inline std::vector<std::uint8_t> seal_ccm_layer(
    const Key128& key, std::uint8_t wire_sec_control,
    std::uint8_t nonce_sec_control, const Ieee64& ieee,
    std::uint32_t frame_counter, const std::vector<std::uint8_t>& aad,
    const std::vector<std::uint8_t>& plaintext,
    AesProvider aes = make_provider()) {
  const int mic_len = mic_length_for_level(wire_sec_control & 0x07u);
  if (mic_len < 0) throw std::runtime_error("reserved security level");
  std::vector<std::uint8_t> output(plaintext.size() +
                                   static_cast<std::size_t>(mic_len));
  zigbee_audit::CcmParams params{};
  params.aes = &aes;
  params.key = key.data();
  params.security_control = wire_sec_control;
  params.nonce_security_control = nonce_sec_control;
  params.ieee = ieee.data();
  params.frame_counter = frame_counter;
  params.aad = aad.data();
  params.aad_length = aad.size();
  params.input = plaintext.data();
  params.input_length = plaintext.size();
  params.output = output.data();
  params.output_capacity = output.size();
  std::size_t written = 0;
  const Status status = ccm_star_seal(params, &written);
  if (status != Status::Ok) {
    throw std::runtime_error("ccm_star_seal failed: " +
                             std::string(zigbee_audit::status_name(status)));
  }
  output.resize(written);
  return output;
}

struct ApsBuildOptions {
  Ieee64 ieee{};
  std::uint32_t frame_counter = 200;
  std::uint8_t level = 5;
  KeyIdentifier key_id = KeyIdentifier::TrustCenterLinkKey;
  Key128 key = zigbee_audit::kDefaultTcLinkKey;
  std::vector<std::uint8_t> asdu = {0x18, 0x01, 0x00, 0x00, 0x02, 0x03};
  std::uint8_t destination_endpoint = 1;
  std::uint8_t source_endpoint = 1;
  std::uint16_t cluster_id = 0x0006; // On/Off
  std::uint16_t profile_id = 0x0104; // ZHA
  std::uint8_t aps_counter = 0x01;
  KsnRule ksn_rule = KsnRule::Auto;
  bool force_ksn = false;
  std::uint8_t ksn = 0;
  int wire_level_override = -1;
  int nonce_level_override = -1; // force nonce sec level normalization
  bool corrupt_mic = false;
};

// Build a complete secured APS data frame (8-byte unicast header + aux +
// CCM* protected ASDU + MIC).
inline std::vector<std::uint8_t> build_aps_frame(const ApsBuildOptions& o) {
  std::vector<std::uint8_t> header;
  header.push_back(0x20); // FC: data type(0), unicast(0), security bit
  header.push_back(o.destination_endpoint);
  std::uint8_t u16[2];
  le_write_u16(u16, o.cluster_id);
  header.insert(header.end(), u16, u16 + 2);
  le_write_u16(u16, o.profile_id);
  header.insert(header.end(), u16, u16 + 2);
  header.push_back(o.source_endpoint);
  header.push_back(o.aps_counter);

  AuxSpec aux_spec;
  aux_spec.level = o.level;
  aux_spec.key_id = o.key_id;
  aux_spec.ext_nonce = true;
  aux_spec.ieee = o.ieee;
  aux_spec.frame_counter = o.frame_counter;
  aux_spec.ksn_rule = o.ksn_rule;
  aux_spec.force_ksn = o.force_ksn;
  aux_spec.ksn = o.ksn;
  aux_spec.wire_level_override = o.wire_level_override;
  const std::vector<std::uint8_t> aux = build_aux_header(aux_spec);

  std::vector<std::uint8_t> aad = header;
  aad.insert(aad.end(), aux.begin(), aux.end());

  const std::uint8_t wire_sec = aux[0];
  const std::uint8_t nonce_sec = o.nonce_level_override >= 0
      ? apply_effective_level(wire_sec,
                              static_cast<std::uint8_t>(o.nonce_level_override))
      : wire_sec;

  std::vector<std::uint8_t> sealed =
      seal_ccm_layer(o.key, wire_sec, nonce_sec, o.ieee, o.frame_counter,
                     aad, o.asdu);
  if (o.corrupt_mic && !sealed.empty()) sealed.back() ^= 0xFFu;

  std::vector<std::uint8_t> frame = header;
  frame.insert(frame.end(), aux.begin(), aux.end());
  frame.insert(frame.end(), sealed.begin(), sealed.end());
  return frame;
}

struct NwkBuildOptions {
  Ieee64 ieee{};
  std::uint16_t source_address = 0x1234;
  std::uint16_t destination_address = 0x0000;
  std::uint8_t radius = 10;
  std::uint8_t sequence_number = 0x10;
  std::uint32_t frame_counter = 100;
  std::uint8_t level = 5;
  KeyIdentifier key_id = KeyIdentifier::NetworkKey;
  Key128 key = key_from_hex("000102030405060708090a0b0c0d0e0f");
  bool ext_nonce = true;
  std::uint8_t ksn = 0;
  KsnRule ksn_rule = KsnRule::Auto;
  bool force_ksn = false;
  int wire_level_override = -1;
  int nonce_level_override = -1;
  bool corrupt_mic = false;
  bool flip_protected_byte = false;
  std::vector<std::uint8_t> payload; // embedded APS frame
};

// Build a complete secured NWK data frame wrapping `payload` (the APS frame).
inline std::vector<std::uint8_t> build_nwk_frame(const NwkBuildOptions& o) {
  std::vector<std::uint8_t> header;
  // Frame Control: protocol version 2 (bits 2..5 -> 0x08) + Security (bit9
  // -> 0x0200) = 0x0208, little-endian on the wire.
  std::uint8_t u16[2];
  le_write_u16(u16, static_cast<std::uint16_t>(0x0200u | (2u << 2)));
  header.insert(header.end(), u16, u16 + 2);
  le_write_u16(u16, o.destination_address);
  header.insert(header.end(), u16, u16 + 2);
  le_write_u16(u16, o.source_address);
  header.insert(header.end(), u16, u16 + 2);
  header.push_back(o.radius);
  header.push_back(o.sequence_number);

  AuxSpec aux_spec;
  aux_spec.level = o.level;
  aux_spec.key_id = o.key_id;
  aux_spec.ext_nonce = o.ext_nonce;
  aux_spec.ieee = o.ieee;
  aux_spec.frame_counter = o.frame_counter;
  aux_spec.ksn_rule = o.ksn_rule;
  aux_spec.force_ksn = o.force_ksn;
  aux_spec.ksn = o.ksn;
  aux_spec.wire_level_override = o.wire_level_override;
  const std::vector<std::uint8_t> aux = build_aux_header(aux_spec);

  std::vector<std::uint8_t> aad = header;
  aad.insert(aad.end(), aux.begin(), aux.end());

  const std::uint8_t wire_sec = aux[0];
  const std::uint8_t nonce_sec = o.nonce_level_override >= 0
      ? apply_effective_level(wire_sec,
                              static_cast<std::uint8_t>(o.nonce_level_override))
      : wire_sec;

  std::vector<std::uint8_t> sealed =
      seal_ccm_layer(o.key, wire_sec, nonce_sec, o.ieee, o.frame_counter,
                     aad, o.payload);
  if (o.flip_protected_byte && sealed.size() > 1) sealed[0] ^= 0x01u;
  if (o.corrupt_mic && !sealed.empty()) sealed.back() ^= 0xFFu;

  std::vector<std::uint8_t> frame = header;
  frame.insert(frame.end(), aux.begin(), aux.end());
  frame.insert(frame.end(), sealed.begin(), sealed.end());
  return frame;
}

struct DualFrameOptions {
  Ieee64 ieee = ieee_from_u64(0x00124B001CC0F29DULL);
  std::uint16_t nwk_source = 0x1234;
  std::uint16_t nwk_destination = 0x0000;
  std::uint8_t nwk_sequence = 0x10;
  std::uint32_t nwk_fc = 100;
  std::uint8_t nwk_level = 5;
  std::uint8_t nwk_ksn = 0;
  Key128 nwk_key = key_from_hex("000102030405060708090a0b0c0d0e0f");
  bool nwk_ext_nonce = true;
  int nwk_wire_level_override = -1;
  int nwk_nonce_level_override = -1;
  bool nwk_corrupt_mic = false;
  bool nwk_flip_protected = false;

  bool aps_use_different_ieee = false;
  Ieee64 aps_ieee = ieee_from_u64(0x000D6FFFFE9AA1B4ULL); // 00:0d:6f:ff:fe:9a:a1:b4
  std::uint32_t aps_fc = 200;
  std::uint8_t aps_level = 5;
  KeyIdentifier aps_key_id = KeyIdentifier::TrustCenterLinkKey;
  Key128 aps_key = zigbee_audit::kDefaultTcLinkKey;
  std::vector<std::uint8_t> zcl = {0x18, 0x01, 0x00, 0x00, 0x02, 0x03,
                                    0x00, 0x01, 0x02};
  bool aps_corrupt_mic = false;
  int aps_wire_level_override = -1;
  int aps_nonce_level_override = -1;
  KsnRule ksn_rule = KsnRule::Auto;
  bool aps_force_ksn = false;
  std::uint8_t aps_ksn = 0;
};

struct DualFrame {
  std::vector<std::uint8_t> raw;
  std::vector<std::uint8_t> aps;
};

inline DualFrame build_dual_frame(const DualFrameOptions& o) {
  const Ieee64 aps_ieee =
      o.aps_use_different_ieee ? o.aps_ieee : o.ieee;

  ApsBuildOptions aps_options;
  aps_options.ieee = aps_ieee;
  aps_options.frame_counter = o.aps_fc;
  aps_options.level = o.aps_level;
  aps_options.key_id = o.aps_key_id;
  aps_options.key = o.aps_key;
  aps_options.asdu = o.zcl;
  aps_options.ksn_rule = o.ksn_rule;
  aps_options.force_ksn = o.aps_force_ksn;
  aps_options.ksn = o.aps_ksn;
  aps_options.wire_level_override = o.aps_wire_level_override;
  aps_options.nonce_level_override = o.aps_nonce_level_override;
  aps_options.corrupt_mic = o.aps_corrupt_mic;
  const std::vector<std::uint8_t> aps_frame = build_aps_frame(aps_options);

  NwkBuildOptions nwk_options;
  nwk_options.ieee = o.ieee;
  nwk_options.source_address = o.nwk_source;
  nwk_options.destination_address = o.nwk_destination;
  nwk_options.sequence_number = o.nwk_sequence;
  nwk_options.frame_counter = o.nwk_fc;
  nwk_options.level = o.nwk_level;
  nwk_options.key_id = KeyIdentifier::NetworkKey;
  nwk_options.key = o.nwk_key;
  nwk_options.ext_nonce = o.nwk_ext_nonce;
  nwk_options.ksn = o.nwk_ksn;
  nwk_options.ksn_rule = o.ksn_rule;
  nwk_options.wire_level_override = o.nwk_wire_level_override;
  nwk_options.nonce_level_override = o.nwk_nonce_level_override;
  nwk_options.corrupt_mic = o.nwk_corrupt_mic;
  nwk_options.flip_protected_byte = o.nwk_flip_protected;
  nwk_options.payload = aps_frame;
  const std::vector<std::uint8_t> raw = build_nwk_frame(nwk_options);
  return {raw, aps_frame};
}

// Fresh engine wired to the reference AES with the standard test topology:
// device A (IEEE 00:12:4b:00:1c:c0:f2:9d) at NWK 0x1234, network key seq 0.
inline std::unique_ptr<zigbee_audit::AuditEngine> make_test_engine(
    zigbee_audit::AuditPolicy policy = zigbee_audit::AuditPolicy{}) {
  auto engine = std::make_unique<zigbee_audit::AuditEngine>(make_provider(),
                                                             policy);
  const Ieee64 device_a = ieee_from_u64(0x00124B001CC0F29DULL);
  engine->register_device(device_a, 0x1234);
  engine->add_network_key(0, key_from_hex("000102030405060708090a0b0c0d0e0f"));
  engine->set_active_network_key_sequence(0);
  return engine;
}

} // namespace zigbee_audit::test_support
