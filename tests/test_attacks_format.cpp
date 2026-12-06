#include <cstdint>
#include <string>
#include <vector>

#include "test_helpers.hpp"

using namespace amf3_test;
using amf3::ErrorCode;

TEST_CASE(Attack_U29_Truncation_Across_All_Header_Positions) {
    CHECK_THROWS_CODE(parseHex(""), ErrorCode::EmptyInput);
    CHECK_THROWS_CODE(parseHex("04"), ErrorCode::TruncatedInput);
    CHECK_THROWS_CODE(parseHex("0480"), ErrorCode::TruncatedInput);
    CHECK_THROWS_CODE(parseHex("04ff"), ErrorCode::TruncatedInput);
    CHECK_THROWS_CODE(parseHex("048080"), ErrorCode::TruncatedInput);
    CHECK_THROWS_CODE(parseHex("04808080"), ErrorCode::TruncatedInput);

    // String header continuation truncated, and declared body missing.
    CHECK_THROWS_CODE(parseHex("0680"), ErrorCode::TruncatedInput);
    CHECK_THROWS_CODE(parseHex("0615"), ErrorCode::TruncatedInput);  // len=10, no bytes
    CHECK_THROWS_CODE(parseHex("06808080"), ErrorCode::TruncatedInput);  // 4th U29 byte missing

    // ByteArray declared length past EOF.
    CHECK_THROWS_CODE(parseHex("0c15"), ErrorCode::TruncatedInput);

    // Vector headers / fixed flags / element bodies truncated.
    CHECK_THROWS_CODE(parseHex("0f03"), ErrorCode::TruncatedInput);      // missing fixed flag
    CHECK_THROWS_CODE(parseHex("0f0300"), ErrorCode::TruncatedInput);   // doubles missing
    CHECK_THROWS_CODE(parseHex("0d030080"), ErrorCode::TruncatedInput);// U29 element cut
    CHECK_THROWS_CODE(parseHex("0e050001"), ErrorCode::TruncatedInput);// count=2, 2nd missing
    CHECK_THROWS_CODE(parseHex("1103"), ErrorCode::TruncatedInput);     // weak flag missing
    CHECK_THROWS_CODE(parseHex("0801"), ErrorCode::TruncatedInput);    // Date double missing

    // Non-throwing API reports the same category.
    amf3::ParseOutcome outcome = amf3::parseSafe(fromHex("0480"));
    CHECK(!outcome.ok);
    CHECK_EQ(outcome.error.code, ErrorCode::TruncatedInput);
    CHECK_EQ(outcome.error.offset, 1u);
}

TEST_CASE(Attack_Unknown_And_Reserved_Markers_Rejected) {
    for (const std::string& hex : {"12", "13", "20", "7f", "fe", "ff"}) {
        CHECK_THROWS_CODE(parseHex(hex), ErrorCode::UnknownMarker);
    }
    // In AdobeClassic dialect 0x11 is unused while 0x10 is Dictionary.
    amf3::ParseOptions adobe;
    adobe.dialect = amf3::Dialect::AdobeClassic;
    CHECK_THROWS_CODE(parseHex("11", adobe), ErrorCode::UnknownMarker);
    CHECK_THROWS_CODE(parseHex("02", adobe), ErrorCode::TruncatedInput);
}

TEST_CASE(Attack_Invalid_Utf8_Payload_Rejected) {
    // 0x06 String, inline length 1, single leading continuation byte 0xC3.
    CHECK_THROWS_CODE(parseHex("0603c3"), ErrorCode::InvalidUtf8);
    // 0x06 String, inline length 2, invalid bytes 0xFF 0xFE.
    CHECK_THROWS_CODE(parseHex("0605fffe"), ErrorCode::InvalidUtf8);
    // Overlong encoding of NUL (C0 80).
    CHECK_THROWS_CODE(parseHex("0605c080"), ErrorCode::InvalidUtf8);
    // Surrogate half encoded as UTF-8 (ED A0 80).
    CHECK_THROWS_CODE(parseHex("0607eda080"), ErrorCode::InvalidUtf8);

    // A NUL inside a length-delimited string VALUE is allowed (binary-safe).
    amf3::ByteWriter w;
    w.writeU8(amf3::markers::STREAMING_ARRAY);
    w.writeU29((1u << 1) | 0x1u);
    w.writeU8(0x01);
    w.writeU8(amf3::markers::STREAMING_STRING);
    const std::string withNul = std::string("a\0b", 3);
    w.writeU29((static_cast<std::uint32_t>(withNul.size()) << 1) | 0x1u);
    w.writeBytes(withNul);
    const amf3::Value root = parseBytes(w.buffer());
    CHECK_EQ(root.dense[0]->text.size(), 3u);
    CHECK(root.dense[0]->text[1] == '\0');
}

TEST_CASE(Attack_Invalid_Flag_Bytes_Rejected) {
    // VectorDouble fixed flag must be 0/1.
    CHECK_THROWS_CODE(parseHex("0f0302"), ErrorCode::InvalidFlag);
    CHECK_THROWS_CODE(parseHex("0f03ff"), ErrorCode::InvalidFlag);
    // Dictionary weak-keys flag must be 0/1.
    CHECK_THROWS_CODE(parseHex("110302"), ErrorCode::InvalidFlag);
    CHECK_THROWS_CODE(parseHex("110309"), ErrorCode::InvalidFlag);
    // AdobeClassic boolean payload strictly 0/1.
    amf3::ParseOptions adobe;
    adobe.dialect = amf3::Dialect::AdobeClassic;
    CHECK_THROWS_CODE(parseHex("0202", adobe), ErrorCode::InvalidBoolean);
    CHECK_THROWS_CODE(parseHex("0203", adobe), ErrorCode::InvalidBoolean);
}

TEST_CASE(Attack_Trailing_Bytes_Detected_By_Default) {
    // Valid Undefined followed by an extra byte.
    CHECK_THROWS_CODE(parseHex("0000"), ErrorCode::TrailingBytes);
    // With full-consumption relaxed the single value is returned.
    amf3::ParseOptions relaxed;
    relaxed.requireFullConsumption = false;
    const amf3::Value value = parseHex("0000", relaxed);
    CHECK(value.type == amf3::Type::Undefined);
}

TEST_CASE(Attack_Declared_Count_Outruns_Input) {
    // Array declares 1000 dense elements after the empty associative key.
    amf3::ByteWriter w;
    w.writeU8(amf3::markers::STREAMING_ARRAY);
    w.writeU29((1000u << 1) | 0x1u);
    w.writeU8(0x01);
    CHECK_THROWS_CODE(parseBytes(w.buffer()), ErrorCode::TruncatedInput);

    // ByteArray length claims 4 GiB-ish via a large U29 header.
    CHECK_THROWS_CODE(parseHex("0cffffffff"), ErrorCode::LimitExceeded);
}
