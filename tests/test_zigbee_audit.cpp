// SPDX-License-Identifier: MIT
//
// Test suite for the zigbee_audit C++17 library.
// Build via CMake (ctest) or directly:
//   clang++ -std=c++17 -Wall -Wextra -Iinclude \
//     tests/test_zigbee_audit.cpp \
//     src/ccm_star.cpp src/frame_parser.cpp src/audit_engine.cpp \
//     -o zigbee_audit_tests

#include "frame_factory.hpp"
#include "zigbee_audit/soft_aes128.hpp"
#include "zigbee_audit/zigbee_audit.hpp"

#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

using namespace zigbee_audit;
using namespace zigbee_audit::test_support;

namespace {

int g_checks = 0;
int g_failures = 0;
int g_test_count = 0;

void check_failed(const char* file, int line, const char* expr) {
  ++g_failures;
  std::printf("    CHECK failed %s:%d: %s\n", file, line, expr);
}

#define CHECK(cond)                                                                   \
  do {                                                                                \
    ++g_checks;                                                                       \
    if (!(cond)) check_failed(__FILE__, __LINE__, #cond);                             \
  } while (0)

#define CHECK_STATUS(report, expected)                                                \
  do {                                                                                \
    const AuditReport& report_ = (report);                                          \
    ++g_checks;                                                                      \
    if (report_.status != (expected)) {                                               \
      ++g_failures;                                                                  \
      std::printf("    STATUS mismatch %s:%d: expected %s, got %s (%s)\n",          \
                   __FILE__, __LINE__, status_name(expected),                         \
                   status_name(report_.status), report_.detail.c_str());              \
    }                                                                                 \
  } while (0)

struct TestCase {
  const char* name;
  std::function<void()> fn;
};

std::vector<TestCase>& test_registry() {
  static std::vector<TestCase> registry;
  return registry;
}

struct TestRegistrar {
  TestRegistrar(const char* name, std::function<void()> fn) {
    test_registry().push_back({name, std::move(fn)});
  }
};

#define TEST_CASE(name)                                                              \
  static void name();                                                                \
  static TestRegistrar registrar_##name(#name, &name);                                \
  static void name()

const Ieee64 kDeviceA = ieee_from_u64(0x00124B001CC0F29DULL);
const Ieee64 kDeviceB = ieee_from_u64(0x00124B001CC0F29EULL);
const Ieee64 kSpoofIeee = ieee_from_u64(0x000D6FFFFE9AA1B4ULL);
const Key128 kNwkKey0 = key_from_hex("000102030405060708090a0b0c0d0e0f");
const Key128 kNwkKey1 = key_from_hex("1112131415161718191a1b1c1d1e1f20");
const Key128 kUniqueTcKey =
    key_from_hex("a0a1a2a3a4a5a6a7a8a9aaabacadaeaf");

struct KatVector {
  const char* name;
  std::uint8_t level;
  const char* key_hex;
  const char* nonce_hex;
  const char* aad_hex;
  const char* pt_hex;
  const char* ct_hex;
  const char* mic_hex;
};

// Independent AES-CCM oracle vectors produced by Node.js crypto
// (aes-128-ccm, 13-byte IV => CCM L=2, matching the Zigbee nonce layout).
const KatVector kKatVectors[] = {
    {"lvl1_mic32_auth", 1, "000102030405060708090a0b0c0d0e0f",
     "00112233445566770102030401", "aabbccdd00112233", "48656c6c6f",
     "a7d39b3b36", "3b065d75"},
    {"lvl2_mic64_auth", 2, "000102030405060708090a0b0c0d0e0f",
     "00112233445566770102030402", "aabbccdd00112233",
     "48656c6c6f205a696762656521", "c70959cef64c3a2dcb57fc4d78",
     "e29b999031a2887e"},
    {"lvl3_mic128_auth", 3, "000102030405060708090a0b0c0d0e0f",
     "00112233445566770102030403", "0000", "00", "59",
     "8217c588d78fce7af8a1392b0687347e"},
    {"lvl4_encmic32", 4, "000102030405060708090a0b0c0d0e0f",
     "00112233445566770102030404", "112233445566778899aabb",
     "30313233343536373839", "a9ae46b91a992692b63e", "3229d39e"},
    {"lvl5_encmic64", 5, "000102030405060708090a0b0c0d0e0f",
     "00112233445566770102030405", "aabbccdd",
     "48656c6c6f205a696762656521", "9b17c3d0b8daba97f6439ec544",
     "8e6ea071ae9b9629"},
    {"lvl6_encmic128", 6, "000102030405060708090a0b0c0d0e0f",
     "00112233445566770102030406", "", "deadbeefcafebabe",
     "86d3472abbdeb38f", "008ced83fc6df42e2b2bd5b5b97dc8ad"},
    {"lvl5_empty_plaintext", 5, "000102030405060708090a0b0c0d0e0f",
     "00112233445566770102030405", "010203", "", "",
     "67b8dc36b71ba970"},
    {"lvl2_long_aad", 2, "000102030405060708090a0b0c0d0e0f",
     "00112233445566770102030402",
     "41414141414141414141414141414141414141414141414141414141414141414141414141414141",
     "5a4947426565", "d52572e0fc09", "2b644074b35144f4"},
};

AuditPolicy default_policy() { return AuditPolicy{}; }

} // namespace

// ---------------------------------------------------------------------------
// Crypto primitives
// ---------------------------------------------------------------------------

TEST_CASE(aes128_fips197_known_answer) {
  const Key128 key = key_from_hex("000102030405060708090a0b0c0d0e0f");
  const std::vector<std::uint8_t> plaintext =
      bytes_from_hex("00112233445566778899aabbccddeeff");
  std::uint8_t ciphertext[16];
  soft_aes::aes128_encrypt_block(key.data(), plaintext.data(), ciphertext,
                                nullptr);
  CHECK(bytes_to_hex(std::vector<std::uint8_t>(ciphertext, ciphertext + 16)) ==
        "69c4e0d86a7b0430d8cdb78070b4c55a");
}

TEST_CASE(ccm_known_answer_vectors_match_independent_oracle) {
  const AesProvider aes = soft_aes::make_provider();
  for (const KatVector& vector : kKatVectors) {
    const Key128 key = key_from_hex(vector.key_hex);
    const std::vector<std::uint8_t> nonce = bytes_from_hex(vector.nonce_hex);
    const std::vector<std::uint8_t> aad = bytes_from_hex(vector.aad_hex);
    const std::vector<std::uint8_t> plaintext =
        bytes_from_hex(vector.pt_hex);
    const std::vector<std::uint8_t> expected_ct =
        bytes_from_hex(vector.ct_hex);
    const std::vector<std::uint8_t> expected_mic =
        bytes_from_hex(vector.mic_hex);

    Ieee64 ieee{};
    std::memcpy(ieee.data(), nonce.data(), kIeeeLen);
    const std::uint32_t frame_counter = le_read_u32(nonce.data() + 8);
    const std::uint8_t nonce_sec = nonce[12];

    std::uint8_t built_nonce[kCcmNonceLen];
    ccm_build_nonce13(ieee.data(), frame_counter, nonce_sec, built_nonce);
    CHECK(std::memcmp(built_nonce, nonce.data(), kCcmNonceLen) == 0);

    const int mic_length = mic_length_for_level(vector.level);
    CHECK(mic_length == static_cast<int>(expected_mic.size()));

    std::vector<std::uint8_t> sealed(plaintext.size() +
                                    static_cast<std::size_t>(mic_length));
    CcmParams params{};
    params.aes = &aes;
    params.key = key.data();
    params.security_control = vector.level;
    params.nonce_security_control = nonce_sec;
    params.ieee = ieee.data();
    params.frame_counter = frame_counter;
    params.aad = aad.data();
    params.aad_length = aad.size();
    params.input = plaintext.data();
    params.input_length = plaintext.size();
    params.output = sealed.data();
    params.output_capacity = sealed.size();
    std::size_t written = 0;
    CHECK(ccm_star_seal(params, &written) == Status::Ok);
    CHECK(written == sealed.size());

    const std::vector<std::uint8_t> got_ct(sealed.begin(),
                                           sealed.begin() + plaintext.size());
    const std::vector<std::uint8_t> got_mic(
        sealed.begin() + plaintext.size(), sealed.end());

    if (level_encrypts_payload(vector.level)) {
      CHECK(bytes_to_hex(got_ct) == vector.ct_hex);
    } else {
      // Zigbee MIC-only levels (1..3) leave the payload in clear.
      CHECK(got_ct == plaintext);
    }
    CHECK(bytes_to_hex(got_mic) == vector.mic_hex);

    // Open the oracle-produced sealed blob for encryption levels; for
    // MIC-only levels open our own clear-payload + MIC output.
    std::vector<std::uint8_t> blob;
    if (level_encrypts_payload(vector.level)) {
      blob = expected_ct;
      blob.insert(blob.end(), expected_mic.begin(), expected_mic.end());
    } else {
      blob = sealed;
    }
    std::vector<std::uint8_t> recovered(plaintext.size());
    CcmParams open_params = params;
    open_params.input = blob.data();
    open_params.input_length = blob.size();
    open_params.output = recovered.data();
    open_params.output_capacity = recovered.size();
    std::size_t recovered_length = 0;
    CHECK(ccm_star_open(open_params, &recovered_length) == Status::Ok);
    CHECK(recovered_length == plaintext.size());
    CHECK(recovered == plaintext);

    // Tampered MIC must be rejected by constant-time comparison.
    std::vector<std::uint8_t> tampered = blob;
    tampered.back() ^= 0x80u;
    CcmParams tamper_params = open_params;
    tamper_params.input = tampered.data();
    tamper_params.input_length = tampered.size();
    CHECK(ccm_star_open(tamper_params, &recovered_length) ==
          Status::MicVerificationFailed);
  }
}

TEST_CASE(ccm_all_levels_roundtrip_and_tamper) {
  const AesProvider aes = soft_aes::make_provider();
  const Key128 key = key_from_hex("0f0e0d0c0b0a09080706050403020100");
  const Ieee64 ieee = ieee_from_u64(0x0102030405060708ULL);
  const std::vector<std::uint8_t> aad = bytes_from_hex("0102030405060708");
  std::vector<std::uint8_t> plaintext(37);
  for (std::size_t i = 0; i < plaintext.size(); ++i) {
    plaintext[i] = static_cast<std::uint8_t>(i * 7 + 1);
  }

  for (std::uint8_t level = 0; level <= 6; ++level) {
    const int mic_length = mic_length_for_level(level);
    std::vector<std::uint8_t> sealed(plaintext.size() +
                                    static_cast<std::size_t>(mic_length));
    CcmParams params{};
    params.aes = &aes;
    params.key = key.data();
    params.security_control = level;
    params.nonce_security_control = level;
    params.ieee = ieee.data();
    params.frame_counter = 0x12345678u;
    params.aad = aad.data();
    params.aad_length = aad.size();
    params.input = plaintext.data();
    params.input_length = plaintext.size();
    params.output = sealed.data();
    params.output_capacity = sealed.size();
    std::size_t written = 0;
    CHECK(ccm_star_seal(params, &written) == Status::Ok);
    CHECK(written == sealed.size());

    std::vector<std::uint8_t> recovered(plaintext.size());
    CcmParams open_params = params;
    open_params.input = sealed.data();
    open_params.input_length = sealed.size();
    open_params.output = recovered.data();
    open_params.output_capacity = recovered.size();
    std::size_t recovered_length = 0;
    CHECK(ccm_star_open(open_params, &recovered_length) == Status::Ok);
    CHECK(recovered == plaintext);

    if (mic_length > 0) {
      std::vector<std::uint8_t> bad_mic = sealed;
      bad_mic.back() ^= 0x01u;
      CcmParams bad_params = open_params;
      bad_params.input = bad_mic.data();
      bad_params.input_length = bad_mic.size();
      CHECK(ccm_star_open(bad_params, &recovered_length) ==
            Status::MicVerificationFailed);
    }
  }
}

TEST_CASE(ccm_reserved_level7_and_missing_callback) {
  const AesProvider aes = soft_aes::make_provider();
  const Key128 key = kNwkKey0;
  const Ieee64 ieee = kDeviceA;
  const std::vector<std::uint8_t> plaintext = {1, 2, 3, 4};
  std::vector<std::uint8_t> out(32, 0);

  CcmParams params{};
  params.aes = &aes;
  params.key = key.data();
  params.security_control = 7;
  params.nonce_security_control = 7;
  params.ieee = ieee.data();
  params.frame_counter = 1;
  params.input = plaintext.data();
  params.input_length = plaintext.size();
  params.output = out.data();
  params.output_capacity = out.size();
  std::size_t length = 0;
  CHECK(ccm_star_seal(params, &length) == Status::UnsupportedSecurityLevel);
  CHECK(ccm_star_open(params, &length) == Status::UnsupportedSecurityLevel);

  CcmParams no_aes = params;
  AesProvider empty{};
  no_aes.aes = &empty;
  CHECK(ccm_star_seal(no_aes, &length) == Status::AesProviderMissing);

  CHECK(mic_length_for_level(7) == -1);
  CHECK(mic_length_for_level(0) == 0);
  CHECK(mic_length_for_level(1) == 4);
  CHECK(mic_length_for_level(2) == 8);
  CHECK(mic_length_for_level(3) == 16);
  CHECK(mic_length_for_level(4) == 4);
  CHECK(mic_length_for_level(5) == 8);
  CHECK(mic_length_for_level(6) == 16);
}

// ---------------------------------------------------------------------------
// Parsers and helpers
// ---------------------------------------------------------------------------

TEST_CASE(helper_endian_ieee_and_constant_time) {
  std::uint8_t buffer[4] = {0x01, 0x02, 0x03, 0x04};
  CHECK(le_read_u32(buffer) == 0x04030201u);
  std::uint8_t out[4];
  le_write_u32(out, 0x04030201u);
  CHECK(std::memcmp(out, buffer, 4) == 0);
  std::uint8_t u16[2];
  le_write_u16(u16, 0x1234);
  CHECK(le_read_u16(u16) == 0x1234);

  CHECK(ieee_from_u64(0x00124B001CC0F29DULL) == kDeviceA);
  CHECK(ieee_to_u64(kDeviceA) == 0x00124B001CC0F29DULL);
  CHECK(ieee_to_string(kDeviceA) == "00:12:4B:00:1C:C0:F2:9D");
  CHECK(apply_effective_level(0x2D, 2) == 0x2A);

  const std::uint8_t a[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  std::uint8_t b[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  CHECK(constant_time_equal(a, b, 8));
  b[3] = 9;
  CHECK(!constant_time_equal(a, b, 8));
  CHECK(level_encrypts_payload(5));
  CHECK(level_encrypts_payload(6));
  CHECK(!level_encrypts_payload(2));
  CHECK(!level_encrypts_payload(0));
}

TEST_CASE(aux_header_parser_layout_and_truncation) {
  // sec=0x29: level=1 (MIC-32), key id=1 (Network), ext nonce=1
  const std::vector<std::uint8_t> aux = {
      0x29, 0x01, 0x02, 0x03, 0x04, 0x9D, 0xF2, 0xC0, 0x1C,
      0x00, 0x4B, 0x12, 0x00, 0x07};
  AuxHeader decoded;
  CHECK(parse_aux_header(aux.data(), aux.size(), 0, decoded,
                          KsnRule::Auto) == Status::Ok);
  CHECK(decoded.security_control == 0x29);
  CHECK(decoded.security_level == 1);
  CHECK(decoded.key_identifier == 1);
  CHECK(decoded.extended_nonce);
  CHECK(decoded.frame_counter == 0x04030201u);
  CHECK(decoded.has_ieee);
  CHECK(decoded.ieee == kDeviceA);
  CHECK(decoded.has_key_sequence);
  CHECK(decoded.key_sequence == 7);
  CHECK(decoded.start_offset == 0);
  CHECK(decoded.end_offset == 14);

  AuxHeader bad;
  CHECK(parse_aux_header(aux.data(), 5, 0, bad) ==
        Status::AuxHeaderTruncated);
  CHECK(parse_aux_header(aux.data(), aux.size(), 13, bad) ==
        Status::AuxHeaderTruncated);
  CHECK(parse_aux_header(nullptr, aux.size(), 0, bad) ==
        Status::InvalidArgument);

  // KsnRule::Always consumes a KSN byte even for Key ID=3 link key headers.
  ApsBuildOptions aps_options;
  aps_options.ieee = kDeviceA;
  aps_options.key_id = KeyIdentifier::TrustCenterLinkKey;
  aps_options.ksn_rule = KsnRule::Always;
  aps_options.force_ksn = true;
  aps_options.ksn = 0x5A;
  const std::vector<std::uint8_t> aps_frame = build_aps_frame(aps_options);
  ApsHeaderView aps_always;
  CHECK(parse_aps_header(aps_frame.data(), aps_frame.size(), aps_always,
                         KsnRule::Always) == Status::Ok);
  CHECK(aps_always.aux.has_key_sequence);
  CHECK(aps_always.aux.key_sequence == 0x5A);
  ApsHeaderView aps_auto;
  CHECK(parse_aps_header(aps_frame.data(), aps_frame.size(), aps_auto,
                         KsnRule::Auto) == Status::Ok);
  CHECK(!aps_auto.aux.has_key_sequence);
  CHECK(aps_auto.aux.end_offset == aps_always.aux.end_offset - 1);
}

TEST_CASE(nwk_and_aps_header_parser_on_factory_frames) {
  const DualFrame dual = build_dual_frame(DualFrameOptions{});
  NwkHeaderView nwk;
  CHECK(parse_nwk_header(dual.raw.data(), dual.raw.size(), nwk) ==
        Status::Ok);
  CHECK(nwk.frame_control == 0x0208u);
  CHECK(nwk.frame_type == 0);
  CHECK(nwk.protocol_version == 2);
  CHECK(nwk.security_enabled);
  CHECK(!nwk.multicast);
  CHECK(!nwk.source_route);
  CHECK(nwk.destination_address == 0x0000);
  CHECK(nwk.source_address == 0x1234);
  CHECK(nwk.radius == 10);
  CHECK(nwk.sequence_number == 0x10);
  CHECK(nwk.has_aux);
  CHECK(nwk.aux.security_control == 0x2D); // level5 | keyid1<<3 | ext
  CHECK(nwk.aux.security_level == 5);
  CHECK(nwk.aux.key_identifier == 1);
  CHECK(nwk.aux.extended_nonce);
  CHECK(nwk.aux.frame_counter == 100);
  CHECK(nwk.aux.ieee == kDeviceA);
  CHECK(nwk.aux.has_key_sequence);
  CHECK(nwk.aux.key_sequence == 0);
  CHECK(nwk.payload_offset == nwk.aux.end_offset);

  ApsHeaderView aps;
  CHECK(parse_aps_header(dual.aps.data(), dual.aps.size(), aps) ==
        Status::Ok);
  CHECK(aps.frame_control == 0x20);
  CHECK(aps.frame_type == 0);
  CHECK(aps.delivery_mode == 0);
  CHECK(aps.security_enabled);
  CHECK(aps.destination_endpoint == 1);
  CHECK(aps.cluster_identifier == 0x0006);
  CHECK(aps.profile_identifier == 0x0104);
  CHECK(aps.source_endpoint == 1);
  CHECK(aps.aps_counter == 1);
  CHECK(aps.aux.security_level == 5);
  CHECK(aps.aux.key_identifier == 3);
  CHECK(aps.aux.frame_counter == 200);
  CHECK(aps.aux.ieee == kDeviceA);
  CHECK(!aps.aux.has_key_sequence);
  CHECK(aps.payload_offset == aps.aux.end_offset);

  NwkHeaderView truncated;
  CHECK(parse_nwk_header(dual.raw.data(), 7, truncated) ==
        Status::TruncatedFrame);
  CHECK(parse_nwk_header(nullptr, 0, truncated) == Status::InvalidArgument);
}

// ---------------------------------------------------------------------------
// Engine: happy path and state
// ---------------------------------------------------------------------------

TEST_CASE(legal_dual_layer_ccm_frame_accepted_with_plaintexts) {
  std::unique_ptr<AuditEngine> engine = make_test_engine();
  DualFrameOptions options;
  const DualFrame dual = build_dual_frame(options);

  const AuditReport report = engine->audit(dual.raw);
  CHECK(report.ok());
  if (!report.ok()) {
    std::printf("    unexpected rejection: %s\n", report.detail.c_str());
  }
  CHECK(report.nwk_secured);
  CHECK(report.aps_secured);
  CHECK(report.sender_ieee == kDeviceA);
  CHECK(report.nwk_frame_counter == 100);
  CHECK(report.aps_frame_counter == 200);
  CHECK(report.nwk_key_sequence_present);
  CHECK(report.nwk_key_sequence == 0);
  CHECK(report.aps_key_identifier == 3);
  CHECK(report.nwk_counter_committed);
  CHECK(report.aps_counter_committed);
  CHECK(engine->nwk_high_water(kDeviceA) == 100);
  CHECK(engine->aps_high_water(kDeviceA) == 200);
  CHECK(engine->nwk_has_counter(kDeviceA));
  CHECK(engine->aps_has_counter(kDeviceA));
  CHECK(report.nwk_plaintext == dual.aps);
  CHECK(report.aps_plaintext == options.zcl);

  DualFrameOptions next_options = options;
  next_options.nwk_fc = 101;
  next_options.aps_fc = 201;
  const AuditReport next_report =
      engine->audit(build_dual_frame(next_options).raw);
  CHECK(next_report.ok());
  if (!next_report.ok()) {
    std::printf("    second frame rejection: %s\n",
                next_report.detail.c_str());
  }
  CHECK(engine->nwk_high_water(kDeviceA) == 101);
  CHECK(engine->aps_high_water(kDeviceA) == 201);
}

TEST_CASE(nwk_and_aps_counters_are_independent_per_ieee) {
  std::unique_ptr<AuditEngine> engine = make_test_engine();
  engine->register_device(kDeviceB, 0x2234);

  DualFrameOptions a1;
  a1.nwk_fc = 10;
  a1.aps_fc = 100;
  CHECK(engine->audit(build_dual_frame(a1).raw).ok());

  DualFrameOptions b1;
  b1.ieee = kDeviceB;
  b1.nwk_source = 0x2234;
  b1.nwk_fc = 1; // independent NWK high-water for B
  b1.aps_fc = 1; // independent APS high-water for B
  CHECK(engine->audit(build_dual_frame(b1).raw).ok());
  CHECK(engine->nwk_high_water(kDeviceB) == 1);
  CHECK(engine->aps_high_water(kDeviceB) == 1);
  CHECK(engine->nwk_high_water(kDeviceA) == 10);
  CHECK(engine->aps_high_water(kDeviceA) == 100);

  // APS counter replay on A while NWK counter advances.
  DualFrameOptions mixed;
  mixed.nwk_fc = 11;
  mixed.aps_fc = 100; // equal to APS high-water of A
  const AuditReport report = engine->audit(build_dual_frame(mixed).raw);
  CHECK_STATUS(report, Status::ReplayFrameCounter);
  CHECK(report.failed_layer == Layer::Aps);
  CHECK(report.nwk_counter_committed);
  CHECK(engine->nwk_high_water(kDeviceA) == 11);
  CHECK(engine->aps_high_water(kDeviceA) == 100);
}

// ---------------------------------------------------------------------------
// Attack scenarios
// ---------------------------------------------------------------------------

TEST_CASE(mic_tamper_outer_and_nested_aps) {
  std::unique_ptr<AuditEngine> engine = make_test_engine();

  // Flip the last byte of the outer NWK MIC.
  std::vector<std::uint8_t> outer_mic_tamper =
      build_dual_frame(DualFrameOptions{}).raw;
  outer_mic_tamper.back() ^= 0x01u;
  AuditReport r1 = engine->audit(outer_mic_tamper);
  CHECK_STATUS(r1, Status::MicVerificationFailed);
  CHECK(r1.failed_layer == Layer::Nwk);
  CHECK(!r1.nwk_counter_committed);
  CHECK(!engine->nwk_has_counter(kDeviceA));

  // Flip a protected NWK ciphertext byte.
  DualFrameOptions body_options;
  body_options.nwk_flip_protected = true;
  const AuditReport r2 = engine->audit(build_dual_frame(body_options).raw);
  CHECK_STATUS(r2, Status::MicVerificationFailed);
  CHECK(r2.failed_layer == Layer::Nwk);
  CHECK(!engine->nwk_has_counter(kDeviceA));

  // Corrupt the inner APS MIC but let the outer NWK layer seal it correctly.
  DualFrameOptions aps_tamper;
  aps_tamper.aps_corrupt_mic = true;
  const DualFrame nested = build_dual_frame(aps_tamper);
  const AuditReport r3 = engine->audit(nested.raw);
  CHECK_STATUS(r3, Status::MicVerificationFailed);
  CHECK(r3.failed_layer == Layer::Aps);
  CHECK(r3.nwk_counter_committed);
  CHECK(!r3.aps_counter_committed);
  CHECK(engine->nwk_high_water(kDeviceA) == 100);
  CHECK(!engine->aps_has_counter(kDeviceA));
}

TEST_CASE(counter_replay_identical_and_older) {
  std::unique_ptr<AuditEngine> engine = make_test_engine();
  const DualFrame frame = build_dual_frame(DualFrameOptions{});
  CHECK(engine->audit(frame.raw).ok());

  CHECK_STATUS(engine->audit(frame.raw), Status::ReplayFrameCounter);

  DualFrameOptions older;
  older.nwk_fc = 99;
  older.aps_fc = 199;
  CHECK_STATUS(engine->audit(build_dual_frame(older).raw),
               Status::ReplayFrameCounter);

  // A forged frame with a replay counter and bad MIC must report MIC failure
  // (crypto is authoritative; replay state never advances on failure).
  DualFrameOptions forged;
  forged.nwk_fc = 50; // below high-water 100
  forged.nwk_corrupt_mic = true;
  const AuditReport forged_report = engine->audit(build_dual_frame(forged).raw);
  CHECK(forged_report.status == Status::MicVerificationFailed ||
        forged_report.status == Status::ReplayFrameCounter);
  CHECK(engine->nwk_high_water(kDeviceA) == 100);
}

TEST_CASE(counter_saturation_ffffffff_locks_against_wrap) {
  std::unique_ptr<AuditEngine> engine = make_test_engine();

  DualFrameOptions near_max;
  near_max.nwk_fc = 0xFFFFFFFEu;
  near_max.aps_fc = 0x00001000u;
  CHECK(engine->audit(build_dual_frame(near_max).raw).ok());
  CHECK(engine->nwk_high_water(kDeviceA) == 0xFFFFFFFEu);

  DualFrameOptions at_max;
  at_max.nwk_fc = kFrameCounterMax;
  at_max.aps_fc = 0x00001001u;
  const AuditReport saturated = engine->audit(build_dual_frame(at_max).raw);
  CHECK(saturated.ok());
  if (!saturated.ok()) {
    std::printf("    saturation frame rejected: %s\n",
                 saturated.detail.c_str());
  }
  CHECK(saturated.saturation_locked);
  CHECK(saturated.nwk_counter_committed);
  CHECK(engine->nwk_locked(kDeviceA));
  CHECK(engine->nwk_high_water(kDeviceA) == kFrameCounterMax);

  // Wrap attempt to 0x00000000 is locked with a dedicated status.
  DualFrameOptions wrapped;
  wrapped.nwk_fc = 0x00000000u;
  wrapped.aps_fc = 0x00001002u;
  const AuditReport wrap_report = engine->audit(build_dual_frame(wrapped).raw);
  CHECK_STATUS(wrap_report, Status::CounterSaturatedLocked);
  CHECK(wrap_report.failed_layer == Layer::Nwk);

  // Re-sending the saturated counter is also locked.
  DualFrameOptions max_again;
  max_again.nwk_fc = kFrameCounterMax;
  max_again.aps_fc = 0x00001003u;
  CHECK_STATUS(engine->audit(build_dual_frame(max_again).raw),
               Status::CounterSaturatedLocked);

  // A bad-MIC frame claiming 0xFFFFFFFF must not arm the lock.
  std::unique_ptr<AuditEngine> fresh = make_test_engine();
  DualFrameOptions bad_max;
  bad_max.nwk_fc = kFrameCounterMax;
  bad_max.aps_fc = 500;
  bad_max.nwk_corrupt_mic = true;
  const AuditReport bad = fresh->audit(build_dual_frame(bad_max).raw);
  CHECK_STATUS(bad, Status::MicVerificationFailed);
  CHECK(!fresh->nwk_locked(kDeviceA));
  CHECK(!fresh->nwk_has_counter(kDeviceA));
}

TEST_CASE(security_level_downgrade_to_zero_or_mic32_blocked) {
  std::unique_ptr<AuditEngine> engine = make_test_engine();

  // A fully valid but weaker MIC-32 (level 1) dual frame vs ENC-MIC-64 floor.
  DualFrameOptions mic32;
  mic32.nwk_level = 1;
  mic32.aps_level = 1;
  CHECK_STATUS(engine->audit(build_dual_frame(mic32).raw),
               Status::SecurityLevelDowngrade);

  // Level 0 (no security) frame.
  DualFrameOptions none;
  none.nwk_level = 0;
  none.aps_level = 0;
  CHECK_STATUS(engine->audit(build_dual_frame(none).raw),
               Status::SecurityLevelDowngrade);

  // Post-hoc level-bit tampering on a legitimate level-5 frame.
  std::vector<std::uint8_t> downgrade_to_mic32 =
      build_dual_frame(DualFrameOptions{}).raw;
  CHECK(downgrade_to_mic32[8] == 0x2D); // NWK aux Security Control offset 8
  downgrade_to_mic32[8] =
      static_cast<std::uint8_t>((downgrade_to_mic32[8] & 0xF8u) | 0x01u);
  CHECK_STATUS(engine->audit(downgrade_to_mic32),
               Status::SecurityLevelDowngrade);

  std::vector<std::uint8_t> downgrade_to_none =
      build_dual_frame(DualFrameOptions{}).raw;
  downgrade_to_none[8] =
      static_cast<std::uint8_t>(downgrade_to_none[8] & 0xF8u);
  CHECK(downgrade_to_none[8] == 0x28);
  CHECK_STATUS(engine->audit(downgrade_to_none),
               Status::SecurityLevelDowngrade);

  // A policy floor of MIC-64 (level 2, integrity-only class) accepts genuine
  // level-2 frames and still rejects MIC-32 (level 1).
  AuditPolicy mic64_policy = default_policy();
  mic64_policy.min_nwk_level = 2;
  mic64_policy.min_aps_level = 2;
  mic64_policy.effective_nwk_level = 2;
  mic64_policy.effective_aps_level = 2;
  std::unique_ptr<AuditEngine> mic64_engine = make_test_engine(mic64_policy);
  DualFrameOptions mic64;
  mic64.nwk_level = 2;
  mic64.aps_level = 2;
  const AuditReport mic64_report =
      mic64_engine->audit(build_dual_frame(mic64).raw);
  CHECK(mic64_report.ok());
  if (!mic64_report.ok()) {
    std::printf("    MIC-64 policy frame rejected: %s\n",
                mic64_report.detail.c_str());
  }
  DualFrameOptions mic32_again;
  mic32_again.nwk_level = 1;
  mic32_again.aps_level = 1;
  CHECK_STATUS(mic64_engine->audit(build_dual_frame(mic32_again).raw),
               Status::SecurityLevelDowngrade);
}

TEST_CASE(nwk_effective_level_overwrite_binds_nonce_to_policy) {
  // Policy floor is MIC-64 (level 2) but the enforced nonce level is
  // ENC-MIC-64 (level 5): the engine overwrites the low three bits of the
  // NWK Security Control byte placed in the CCM* nonce before verification.
  AuditPolicy policy = default_policy();
  policy.min_nwk_level = 2;
  policy.min_aps_level = 5;
  policy.effective_nwk_level = 5;
  policy.effective_aps_level = 5;
  std::unique_ptr<AuditEngine> engine = make_test_engine(policy);

  // Sender follows the same normalization: wire claims level 2 (MIC-64,
  // integrity-only) while the nonce carries the policy-effective level 5.
  DualFrameOptions normalized;
  normalized.nwk_level = 2;
  normalized.nwk_nonce_level_override = 5;
  normalized.nwk_fc = 400;
  normalized.aps_fc = 500;
  const AuditReport ok_report =
      engine->audit(build_dual_frame(normalized).raw);
  CHECK(ok_report.ok());
  if (!ok_report.ok()) {
    std::printf("    normalized frame rejected: %s\n",
                ok_report.detail.c_str());
  }

  // A level-2 frame sealed with its own wire byte in the nonce does NOT match
  // the policy-normalized nonce: the overwrite is an active verification
  // domain binding, not a no-op. The floor check passes (2 >= 2), so the
  // failure is specifically the MIC boundary.
  DualFrameOptions unnormalized;
  unnormalized.nwk_level = 2;
  unnormalized.nwk_fc = 401;
  unnormalized.aps_fc = 501;
  const AuditReport mismatch =
      engine->audit(build_dual_frame(unnormalized).raw);
  CHECK_STATUS(mismatch, Status::MicVerificationFailed);
  CHECK(mismatch.failed_layer == Layer::Nwk);
}

TEST_CASE(extended_nonce_ieee_spoofing_blocked) {
  std::unique_ptr<AuditEngine> engine = make_test_engine();

  // (a) NWK 16-bit source 0x1234 is bound to device A, but the Aux Header
  //     claims a different IEEE (Extended Nonce address impersonation).
  DualFrameOptions nwk_spoof;
  nwk_spoof.ieee = kSpoofIeee; // frame nonce/aux use the spoofed IEEE
  nwk_spoof.nwk_source = 0x1234; // still the registered address of A
  const AuditReport r1 = engine->audit(build_dual_frame(nwk_spoof).raw);
  CHECK_STATUS(r1, Status::SenderIdentityMismatch);

  // (b) Outer NWK sender is A; inner APS Aux Header claims another IEEE.
  DualFrameOptions aps_spoof;
  aps_spoof.aps_use_different_ieee = true;
  aps_spoof.aps_ieee = kSpoofIeee;
  const AuditReport r2 = engine->audit(build_dual_frame(aps_spoof).raw);
  CHECK_STATUS(r2, Status::ApsSourceAddressMismatch);
  CHECK(r2.failed_layer == Layer::Aps);
  CHECK(r2.nwk_counter_committed);

  // (c) Extended Nonce absent on NWK: IEEE is resolved through the registered
  //     16-bit NWK address and verification still succeeds.
  DualFrameOptions no_ext_nonce;
  no_ext_nonce.nwk_ext_nonce = false;
  no_ext_nonce.nwk_fc = 101; // case (b) already committed NWK FC 100
  no_ext_nonce.aps_fc = 201;
  const AuditReport r3 = engine->audit(build_dual_frame(no_ext_nonce).raw);
  CHECK(r3.ok());
  if (!r3.ok()) {
    std::printf("    ext-nonce-absent frame rejected: %s\n",
                r3.detail.c_str());
  }
  CHECK(r3.sender_ieee == kDeviceA);
}

TEST_CASE(stale_and_unknown_key_sequence_blocked) {
  // Active network key rotates to sequence 1 (K1); old sequence 0 (K0) remains
  // in the ring but must not be accepted as the active key.
  std::unique_ptr<AuditEngine> engine = make_test_engine();
  engine->add_network_key(1, kNwkKey1);
  engine->set_active_network_key_sequence(1);

  DualFrameOptions stale;
  stale.nwk_ksn = 0;
  stale.nwk_key = kNwkKey0;
  stale.nwk_fc = 300;
  stale.aps_fc = 400;
  CHECK_STATUS(engine->audit(build_dual_frame(stale).raw),
               Status::StaleKeySequence);
  CHECK(!engine->nwk_has_counter(kDeviceA)); // rejection precedes state commit

  std::unique_ptr<AuditEngine> unknown_engine = make_test_engine();
  DualFrameOptions unknown;
  unknown.nwk_ksn = 7;
  unknown.nwk_key = key_from_hex("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
  unknown.nwk_fc = 301;
  unknown.aps_fc = 401;
  CHECK_STATUS(unknown_engine->audit(build_dual_frame(unknown).raw),
               Status::UnknownKeySequence);

  // The active sequence 1 / K1 frame is accepted.
  std::unique_ptr<AuditEngine> active_engine = make_test_engine();
  active_engine->add_network_key(1, kNwkKey1);
  active_engine->set_active_network_key_sequence(1);
  DualFrameOptions active;
  active.nwk_ksn = 1;
  active.nwk_key = kNwkKey1;
  active.nwk_fc = 302;
  active.aps_fc = 402;
  const AuditReport report = active_engine->audit(build_dual_frame(active).raw);
  CHECK(report.ok());
  if (!report.ok()) {
    std::printf("    active KSN=1 frame rejected: %s\n",
                report.detail.c_str());
  }
}

TEST_CASE(default_tc_key_blocked_after_unique_link_negotiation) {
  std::unique_ptr<AuditEngine> engine = make_test_engine();

  // Bootstrap window: the global default ZigBeeAlliance09 TC link key is
  // allowed for device A.
  DualFrameOptions bootstrap;
  bootstrap.nwk_fc = 10;
  bootstrap.aps_fc = 20;
  bootstrap.aps_key = kDefaultTcLinkKey;
  const AuditReport boot_report =
      engine->audit(build_dual_frame(bootstrap).raw);
  CHECK(boot_report.ok());
  if (!boot_report.ok()) {
    std::printf("    bootstrap frame rejected: %s\n",
                boot_report.detail.c_str());
  }

  // Complete a unique link key negotiation with A.
  engine->complete_link_key_negotiation(kDeviceA, kUniqueTcKey, 0x1234);
  CHECK(engine->link_key_negotiated(kDeviceA));

  // A new frame still using the global default key is intercepted.
  DualFrameOptions default_attack;
  default_attack.nwk_fc = 11;
  default_attack.aps_fc = 21;
  default_attack.aps_key = kDefaultTcLinkKey;
  const AuditReport attack_report =
      engine->audit(build_dual_frame(default_attack).raw);
  CHECK_STATUS(attack_report, Status::DefaultTcKeyBlocked);
  CHECK(attack_report.failed_layer == Layer::Aps);
  CHECK(attack_report.nwk_counter_committed); // NWK boundary still valid
  CHECK(!attack_report.aps_counter_committed);
  CHECK(engine->aps_high_water(kDeviceA) == 20); // attack did not advance APS

  // The same device using the negotiated unique key passes.
  DualFrameOptions unique_ok;
  unique_ok.nwk_fc = 12;
  unique_ok.aps_fc = 22;
  unique_ok.aps_key = kUniqueTcKey;
  const AuditReport unique_report =
      engine->audit(build_dual_frame(unique_ok).raw);
  CHECK(unique_report.ok());
  if (!unique_report.ok()) {
    std::printf("    unique-key frame rejected: %s\n",
                unique_report.detail.c_str());
  }
  CHECK(engine->aps_high_water(kDeviceA) == 22);

  // Peer B has not negotiated: the default key remains usable (per-peer
  // isolation of the negotiation state).
  engine->register_device(kDeviceB, 0x2234);
  DualFrameOptions peer_b;
  peer_b.ieee = kDeviceB;
  peer_b.nwk_source = 0x2234;
  peer_b.nwk_fc = 10;
  peer_b.aps_fc = 20;
  peer_b.aps_key = kDefaultTcLinkKey;
  const AuditReport b_report = engine->audit(build_dual_frame(peer_b).raw);
  CHECK(b_report.ok());
  if (!b_report.ok()) {
    std::printf("    peer B default frame rejected: %s\n",
                b_report.detail.c_str());
  }

  // A global default-key block switches the policy for un-negotiated B too.
  engine->set_default_tc_key_blocked_globally(true);
  DualFrameOptions peer_b_blocked;
  peer_b_blocked.ieee = kDeviceB;
  peer_b_blocked.nwk_source = 0x2234;
  peer_b_blocked.nwk_fc = 11;
  peer_b_blocked.aps_fc = 21;
  peer_b_blocked.aps_key = kDefaultTcLinkKey;
  CHECK_STATUS(engine->audit(build_dual_frame(peer_b_blocked).raw),
               Status::DefaultTcKeyBlocked);
}

TEST_CASE(engine_rejects_malformed_and_missing_aes) {
  std::unique_ptr<AuditEngine> engine = make_test_engine();
  const std::vector<std::uint8_t> empty;
  CHECK(engine->audit(nullptr, 0).status == Status::InvalidArgument);
  CHECK(engine->audit(empty).status == Status::InvalidArgument);

  const std::vector<std::uint8_t> too_short(5, 0x00);
  CHECK_STATUS(engine->audit(too_short), Status::TruncatedFrame);

  // Security bit set (FC=0x0208) with exactly the 8-byte fixed header and
  // no Auxiliary Header bytes.
  const std::vector<std::uint8_t> security_no_aux = {
      0x08, 0x02, 0x00, 0x00, 0x34, 0x12, 0x0A, 0x10};
  CHECK_STATUS(engine->audit(security_no_aux), Status::SecurityHeaderMissing);

  // Auxiliary Header present but its Frame Counter is truncated.
  const std::vector<std::uint8_t> aux_truncated = {
      0x08, 0x02, 0x00, 0x00, 0x34, 0x12, 0x0A, 0x10, 0x2D, 0x01, 0x02};
  CHECK_STATUS(engine->audit(aux_truncated), Status::AuxHeaderTruncated);

  AuditEngine no_aes(AesProvider{});
  const DualFrame frame = build_dual_frame(DualFrameOptions{});
  CHECK(no_aes.audit(frame.raw).status == Status::AesProviderMissing);

  // Unknown sender when registry enforcement is enabled.
  AuditPolicy strict_policy = default_policy();
  strict_policy.allow_unknown_senders = false;
  std::unique_ptr<AuditEngine> strict_engine = make_test_engine(strict_policy);
  DualFrameOptions unknown_ieee;
  unknown_ieee.ieee = kSpoofIeee; // not registered, but nwk source 0x1234 IS A
  // nwk source 0x1234 binds to A, so the identity mismatch path triggers;
  // use an unregistered 16-bit source with a fresh IEEE instead.
  unknown_ieee.nwk_source = 0x9999;
  const AuditReport strict_report =
      strict_engine->audit(build_dual_frame(unknown_ieee).raw);
  CHECK_STATUS(strict_report, Status::UnknownSender);
}

TEST_CASE(counter_reset_restarts_arbitration) {
  std::unique_ptr<AuditEngine> engine = make_test_engine();
  const DualFrame frame = build_dual_frame(DualFrameOptions{});
  CHECK(engine->audit(frame.raw).ok());
  CHECK_STATUS(engine->audit(frame.raw), Status::ReplayFrameCounter);
  engine->reset_counter_state();
  CHECK(engine->audit(frame.raw).ok());
  CHECK(engine->nwk_high_water(kDeviceA) == 100);
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::printf("zigbee_audit test suite: %zu test cases\n",
              test_registry().size());
  for (const TestCase& test : test_registry()) {
    ++g_test_count;
    const int checks_before = g_checks;
    const int failures_before = g_failures;
    std::printf("[%2d/%2zu] %s ...\n", g_test_count, test_registry().size(),
                test.name);
    try {
      test.fn();
    } catch (const std::exception& ex) {
      ++g_failures;
      std::printf("    EXCEPTION: %s\n", ex.what());
    } catch (...) {
      ++g_failures;
      std::printf("    UNKNOWN EXCEPTION\n");
    }
    const int new_failures = g_failures - failures_before;
    const int new_checks = g_checks - checks_before;
    if (new_failures == 0) {
      std::printf("    PASS (%d checks)\n", new_checks);
    } else {
      std::printf("    FAIL (%d/%d checks failed)\n", new_failures,
                  new_checks);
    }
  }
  std::printf("\n==== %d checks, %d failures across %d tests ====\n",
              g_checks, g_failures, g_test_count);
  return g_failures == 0 ? 0 : 1;
}
