// SPDX-License-Identifier: MIT
//
// Minimal embeddable usage demo: installs the header-only reference AES-128
// as the host block-cipher callback, provisions a device/network/TC key,
// builds a legal dual-layer NWK+APS CCM* frame with the library, and runs
// the stateful audit engine against the headline attack scenarios.
//
// Build: cmake -S . -B build && cmake --build build --target zigbee_audit_demo
// Or directly:
//   clang++ -std=c++17 -Iinclude examples/demo_audit.cpp \
//     src/ccm_star.cpp src/frame_parser.cpp src/audit_engine.cpp \
//     -o demo_audit && ./demo_audit

#include "zigbee_audit/soft_aes128.hpp"
#include "zigbee_audit/zigbee_audit.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace zigbee_audit;

namespace {

Key128 key_from_hex(const char* hex) {
  Key128 key{};
  for (int i = 0; i < 16; ++i) {
    unsigned int byte = 0;
    std::sscanf(hex + 2 * i, "%2x", &byte);
    key[i] = static_cast<std::uint8_t>(byte);
  }
  return key;
}

void append_u16_le(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
}

void append_u32_le(std::vector<std::uint8_t>& out, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    out.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu));
  }
}

std::vector<std::uint8_t> make_aux_header(std::uint8_t level,
                                          KeyIdentifier key_id,
                                          const Ieee64& ieee,
                                          std::uint32_t frame_counter,
                                          std::uint8_t key_sequence,
                                          bool with_key_sequence) {
  std::vector<std::uint8_t> aux;
  const std::uint8_t security_control = static_cast<std::uint8_t>(
      (level & 0x07u) |
      ((static_cast<std::uint8_t>(key_id) & 0x03u) << 3) | 0x20u); // ext nonce
  aux.push_back(security_control);
  append_u32_le(aux, frame_counter);
  aux.insert(aux.end(), ieee.begin(), ieee.end());
  if (with_key_sequence) aux.push_back(key_sequence);
  return aux;
}

std::vector<std::uint8_t> ccm_seal(const Key128& key,
                                   std::uint8_t security_control,
                                   const Ieee64& ieee,
                                   std::uint32_t frame_counter,
                                   const std::vector<std::uint8_t>& aad,
                                   const std::vector<std::uint8_t>& plaintext,
                                   const AesProvider& aes) {
  const int mic_length = mic_length_for_level(security_control & 0x07u);
  if (mic_length < 0) std::exit(2);
  std::vector<std::uint8_t> sealed(plaintext.size() +
                                  static_cast<std::size_t>(mic_length));
  CcmParams params{};
  params.aes = &aes;
  params.key = key.data();
  params.security_control = security_control;
  params.nonce_security_control = security_control;
  params.ieee = ieee.data();
  params.frame_counter = frame_counter;
  params.aad = aad.data();
  params.aad_length = aad.size();
  params.input = plaintext.data();
  params.input_length = plaintext.size();
  params.output = sealed.data();
  params.output_capacity = sealed.size();
  std::size_t written = 0;
  if (ccm_star_seal(params, &written) != Status::Ok) {
    std::fprintf(stderr, "ccm_star_seal failed\n");
    std::exit(2);
  }
  sealed.resize(written);
  return sealed;
}

int g_failures = 0;

void expect(const char* label, const AuditReport& report, Status expected) {
  const bool ok = report.status == expected;
  if (!ok) ++g_failures;
  std::printf("  [%s] %-38s -> %-26s (expected %s)%s\n",
              ok ? "PASS" : "FAIL", label, status_name(report.status),
              status_name(expected),
              ok ? "" : ("  detail: " + report.detail).c_str());
}

} // namespace

int main() {
  const AesProvider aes = soft_aes::make_provider();
  const Ieee64 device = ieee_from_u64(0x00124B001CC0F29DULL);
  const Key128 nwk_key = key_from_hex("000102030405060708090a0b0c0d0e0f");
  const Key128 unique_tc_key =
      key_from_hex("a0a1a2a3a4a5a6a7a8a9aaabacadaeaf");

  AuditEngine engine(aes, AuditPolicy{});
  engine.register_device(device, 0x1234);
  engine.add_network_key(0, nwk_key);
  engine.set_active_network_key_sequence(0);

  // Build a dual-layer frame: inner APS (TC link key, ENC-MIC-64) carrying a
  // ZCL-like ASDU, outer NWK (network key seq 0, ENC-MIC-64) wrapping it.
  auto build_dual_frame = [&](std::uint32_t nwk_fc, std::uint32_t aps_fc,
                              const Key128& aps_key,
                              std::uint8_t nwk_level = 5,
                              std::uint8_t aps_level = 5) {
    std::vector<std::uint8_t> aps_header = {0x20, 0x01}; // FC + dst EP
    append_u16_le(aps_header, 0x0006); // Cluster On/Off
    append_u16_le(aps_header, 0x0104); // Profile ZHA
    aps_header.push_back(0x01);         // source endpoint
    aps_header.push_back(0x01);         // APS counter
    const std::vector<std::uint8_t> aps_aux =
        make_aux_header(aps_level, KeyIdentifier::TrustCenterLinkKey, device,
                        aps_fc, 0, false);
    std::vector<std::uint8_t> aps_aad = aps_header;
    aps_aad.insert(aps_aad.end(), aps_aux.begin(), aps_aux.end());
    const std::vector<std::uint8_t> zcl_asdu = {0x18, 0x01, 0x00, 0x00,
                                                0x02, 0x03};
    const std::vector<std::uint8_t> aps_sealed =
        ccm_seal(aps_key, aps_aux[0], device, aps_fc, aps_aad, zcl_asdu, aes);
    std::vector<std::uint8_t> aps_frame = aps_header;
    aps_frame.insert(aps_frame.end(), aps_aux.begin(), aps_aux.end());
    aps_frame.insert(aps_frame.end(), aps_sealed.begin(), aps_sealed.end());

    std::vector<std::uint8_t> nwk_header;
    append_u16_le(nwk_header, static_cast<std::uint16_t>(0x0200u | (2u << 2)));
    append_u16_le(nwk_header, 0x0000); // destination NWK
    append_u16_le(nwk_header, 0x1234); // source NWK
    nwk_header.push_back(0x0A);       // radius
    nwk_header.push_back(0x10);        // NWK sequence
    const std::vector<std::uint8_t> nwk_aux =
        make_aux_header(nwk_level, KeyIdentifier::NetworkKey, device, nwk_fc,
                        0, true);
    std::vector<std::uint8_t> nwk_aad = nwk_header;
    nwk_aad.insert(nwk_aad.end(), nwk_aux.begin(), nwk_aux.end());
    const std::vector<std::uint8_t> nwk_sealed =
        ccm_seal(nwk_key, nwk_aux[0], device, nwk_fc, nwk_aad, aps_frame,
                 aes);
    std::vector<std::uint8_t> frame = nwk_header;
    frame.insert(frame.end(), nwk_aux.begin(), nwk_aux.end());
    frame.insert(frame.end(), nwk_sealed.begin(), nwk_sealed.end());
    return frame;
  };

  std::printf("zigbee_audit demo - dual-layer NWK+APS CCM* arbitration\n\n");

  const std::vector<std::uint8_t> legal =
      build_dual_frame(100, 200, kDefaultTcLinkKey);
  expect("legal bootstrap dual frame", engine.audit(legal), Status::Ok);

  expect("identical replay (FC=100)", engine.audit(legal),
         Status::ReplayFrameCounter);

  std::vector<std::uint8_t> mic_tampered =
      build_dual_frame(101, 201, kDefaultTcLinkKey);
  mic_tampered.back() ^= 0x01u; // flip outer NWK MIC byte
  expect("outer NWK MIC tamper", engine.audit(mic_tampered),
         Status::MicVerificationFailed);

  const std::vector<std::uint8_t> downgraded =
      build_dual_frame(102, 202, kDefaultTcLinkKey, /*nwk_level=*/1,
                       /*aps_level=*/1);
  expect("Security Level downgrade to MIC-32", engine.audit(downgraded),
         Status::SecurityLevelDowngrade);

  // Establish a unique Trust Center link key for the device.
  engine.complete_link_key_negotiation(device, unique_tc_key, 0x1234);

  const std::vector<std::uint8_t> default_key_after =
      build_dual_frame(103, 203, kDefaultTcLinkKey);
  expect("default ZigBeeAlliance09 key after negotiation",
         engine.audit(default_key_after), Status::DefaultTcKeyBlocked);

  const std::vector<std::uint8_t> unique_key_frame =
      build_dual_frame(104, 204, unique_tc_key);
  expect("negotiated unique link key frame", engine.audit(unique_key_frame),
         Status::Ok);

  std::printf("\n%s\n", g_failures == 0 ? "All demo scenarios behaved as expected."
                                        : "Some demo scenarios mismatched.");
  return g_failures == 0 ? 0 : 1;
}
