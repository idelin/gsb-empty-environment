#include "test_framework.hpp"

#include "isa100/security_header.hpp"

using namespace isa100;
using namespace isa100_test;

TEST_CASE(security_control_encodes_level_and_key_mode) {
    CHECK_EQ(static_cast<int>(make_security_control(SecurityLevel::Mic32, KeyIdMode::Implicit)), 0x01);
    CHECK_EQ(static_cast<int>(make_security_control(SecurityLevel::Mic64, KeyIdMode::KeyIndex)), 0x0A);
    CHECK_EQ(static_cast<int>(make_security_control(SecurityLevel::EncMic32, KeyIdMode::KeySource4Index)),
             0x15);
    CHECK_EQ(static_cast<int>(make_security_control(SecurityLevel::EncMic128, KeyIdMode::KeySource8Index)),
             0x1F);

    const Bytes full_source8 = {0x1F, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09};
    const auto decoded = decode_aux_security_header(full_source8);
    CHECK_STATUS_OK(decoded.status());
    CHECK_EQ(static_cast<int>(decoded.value().header.level), 7);
    CHECK_EQ(static_cast<int>(decoded.value().header.key_mode), 3);
    CHECK_EQ(decoded.value().consumed, 10u);
    CHECK_EQ(decoded.value().header.key_index, 0x09u);
    CHECK_EQ(hex_encode(decoded.value().header.key_source), "0102030405060708");

    const auto implicit = decode_aux_security_header(Bytes{0x07});
    CHECK_STATUS_OK(implicit.status());
    CHECK_EQ(static_cast<int>(implicit.value().header.level), 7);
    CHECK_EQ(static_cast<int>(implicit.value().header.key_mode), 0);
    CHECK_EQ(implicit.value().consumed, 1u);
}

TEST_CASE(aux_header_implicit_mode) {
    AuxSecurityHeader header;
    header.level = SecurityLevel::EncMic128;
    header.key_mode = KeyIdMode::Implicit;
    const Bytes wire = header.encode();
    CHECK_EQ(hex_encode(wire), "07");

    const auto parsed = decode_aux_security_header(wire);
    CHECK_STATUS_OK(parsed.status());
    CHECK_EQ(parsed.value().consumed, 1u);
    CHECK_EQ(static_cast<int>(parsed.value().header.level), 7);
    CHECK_EQ(static_cast<int>(parsed.value().header.key_mode), 0);
}

TEST_CASE(aux_header_key_index_mode_roundtrip) {
    AuxSecurityHeader header;
    header.level = SecurityLevel::Mic64;
    header.key_mode = KeyIdMode::KeyIndex;
    header.key_index = 0x2A;
    const Bytes wire = header.encode();
    CHECK_EQ(hex_encode(wire), "0a2a");
    CHECK_EQ(header.encoded_size(), 2u);

    const auto parsed = decode_aux_security_header(wire);
    CHECK_STATUS_OK(parsed.status());
    CHECK_EQ(parsed.value().consumed, 2u);
    CHECK_EQ(parsed.value().header.key_index, 0x2Au);
    CHECK(parsed.value().header.key_source.empty());
}

TEST_CASE(aux_header_key_source_4_and_8_roundtrip) {
    AuxSecurityHeader four;
    four.level = SecurityLevel::EncMic32;
    four.key_mode = KeyIdMode::KeySource4Index;
    four.key_source = hex_decode("01020304");
    four.key_index = 0x07;
    const Bytes wire4 = four.encode();
    CHECK_EQ(hex_encode(wire4), "150102030407");

    const auto parsed4 = decode_aux_security_header(wire4);
    CHECK_STATUS_OK(parsed4.status());
    CHECK_EQ(parsed4.value().consumed, 6u);
    CHECK_EQ(hex_encode(parsed4.value().header.key_source), "01020304");
    CHECK_EQ(parsed4.value().header.key_index, 0x07u);

    AuxSecurityHeader eight;
    eight.level = SecurityLevel::Mic128;
    eight.key_mode = KeyIdMode::KeySource8Index;
    eight.key_source = hex_decode("0200000000000001");
    eight.key_index = 0x09;
    const Bytes wire8 = eight.encode();
    CHECK_EQ(hex_encode(wire8), "1b020000000000000109");

    const auto parsed8 = decode_aux_security_header(wire8);
    CHECK_STATUS_OK(parsed8.status());
    CHECK_EQ(parsed8.value().consumed, 10u);
    CHECK_EQ(hex_encode(parsed8.value().header.key_source), "0200000000000001");
    CHECK_EQ(parsed8.value().header.key_index, 0x09u);
}

TEST_CASE(aux_header_rejects_truncation_and_bad_source) {
    CHECK_ERROR_CODE(decode_aux_security_header(Bytes{}), ErrorCode::MalformedSecurityHeader);

    // 0x12 selects KeySource4Index but no source/index bytes follow.
    CHECK_ERROR_CODE(decode_aux_security_header(Bytes{0x12}), ErrorCode::MalformedSecurityHeader);

    // KeyIndex mode needs the index octet.
    CHECK_ERROR_CODE(decode_aux_security_header(Bytes{0x0A}), ErrorCode::MalformedSecurityHeader);

    AuxSecurityHeader bad;
    bad.key_mode = KeyIdMode::KeySource4Index;
    bad.key_source = hex_decode("010203"); // wrong length
    CHECK(bad.encode().empty());

    Bytes output;
    CHECK(!bad.encode_into(output).ok());
}

TEST_CASE(security_level_info_mapping) {
    CHECK_EQ(security_level_info(SecurityLevel::Mic32).mic_bytes, 4u);
    CHECK_EQ(security_level_info(SecurityLevel::Mic64).mic_bytes, 8u);
    CHECK_EQ(security_level_info(SecurityLevel::Mic128).mic_bytes, 16u);
    CHECK(security_level_info(SecurityLevel::EncMic32).encrypts_payload);
    CHECK(security_level_info(SecurityLevel::EncMic128).has_mic);
    CHECK(!security_level_info(SecurityLevel::Mic64).encrypts_payload);
    CHECK(!security_level_info(SecurityLevel::EncOnly).has_mic);
}
