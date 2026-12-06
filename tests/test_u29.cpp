#include <cmath>
#include <cstdint>

#include "test_helpers.hpp"

using namespace amf3_test;
using amf3::ErrorCode;

TEST_CASE(U29_Direct_Wire_Rules) {
    const std::uint8_t cases[][5] = {
        {0x00},
        {0x7F},
        {0x81, 0x00},
        {0xFF, 0x7F},
        {0x81, 0x80, 0x00},
        {0xFF, 0xFF, 0x7F},
        {0x80, 0xC0, 0x80, 0x00},
        {0xFF, 0xFF, 0xFF, 0xFF},
    };
    const std::uint32_t expected[] = {0,    0x7F, 0x80,     0x3FFF,
                                      0x4000, 0x1FFFFF, 0x200000, 0x1FFFFFFF};
    const std::size_t lengths[] = {1, 1, 2, 2, 3, 3, 4, 4};

    for (std::size_t i = 0; i < 8; ++i) {
        const amf3::U29Result result = amf3::decodeU29(cases[i], lengths[i] == 4 ? 4 : lengths[i]);
        // For the 3-byte-form cases the buffer may contain only the bytes used.
        CHECK(result.ok);
        CHECK_EQ(result.value, expected[i]);
        CHECK_EQ(result.length, lengths[i]);
    }

    // Explicit fourth-byte full-width case: 0xFF as the 4th byte is data.
    const std::uint8_t maxU29[4] = {0xFF, 0xFF, 0xFF, 0xFF};
    amf3::U29Result maxResult = amf3::decodeU29(maxU29, 4);
    CHECK(maxResult.ok);
    CHECK_EQ(maxResult.value, 0x1FFFFFFFu);
    CHECK_EQ(maxResult.length, 4u);

    // Continuation bit set with missing following bytes must truncate.
    const std::uint8_t truncated1[1] = {0x80};
    CHECK_EQ(amf3::decodeU29(truncated1, 1).error, ErrorCode::TruncatedInput);
    const std::uint8_t truncated2[1] = {0xFF};
    CHECK_EQ(amf3::decodeU29(truncated2, 1).error, ErrorCode::TruncatedInput);
    const std::uint8_t truncated3[2] = {0x80, 0x80};
    CHECK_EQ(amf3::decodeU29(truncated3, 2).error, ErrorCode::TruncatedInput);
    const std::uint8_t truncated4[3] = {0x80, 0x80, 0x80};  // needs 4th
    CHECK_EQ(amf3::decodeU29(truncated4, 3).error, ErrorCode::TruncatedInput);
    CHECK_EQ(amf3::decodeU29(nullptr, 0).error, ErrorCode::TruncatedInput);

    // Encoder round-trips every boundary.
    const std::uint32_t boundaries[] = {0, 1, 0x7F, 0x80, 0x3FFF, 0x4000,
                                       0x1FFFFF, 0x200000, 0x1FFFFFFF};
    for (std::uint32_t value : boundaries) {
        std::uint8_t encoded[4] = {};
        const std::size_t written = amf3::encodeU29(value, encoded);
        const amf3::U29Result decoded = amf3::decodeU29(encoded, written);
        CHECK(decoded.ok);
        CHECK_EQ(decoded.value, value);
        CHECK_EQ(decoded.length, written);
    }
}

TEST_CASE(U29_Sign_Extension_Is_29_Bit) {
    CHECK_EQ(amf3::signExtendS29(0x00000000u), 0);
    CHECK_EQ(amf3::signExtendS29(0x0FFFFFFFu), 268435455);  // bit28 clear
    CHECK_EQ(amf3::signExtendS29(0x10000000u), -268435456);  // 2^28 sign bit
    CHECK_EQ(amf3::signExtendS29(0x1FFFFFFFu), -1);
}

TEST_CASE(Streaming_Integer_Marker_And_Truncation) {
    CHECK_EQ(parseHex("0401").integer, 1);
    CHECK_EQ(parseHex("047f").integer, 127);
    CHECK_EQ(parseHex("048100").integer, 128);
    CHECK_EQ(parseHex("04ff7f").integer, 0x3FFF);
    CHECK_EQ(parseHex("04818000").integer, 0x4000);
    CHECK_EQ(parseHex("04ffff7f").integer, 0x1FFFFF);
    CHECK_EQ(parseHex("0480c08000").integer, 2097152);
    CHECK_EQ(parseHex("04ffffffff").integer, -1);  // 4 full bytes, sign extended
    CHECK_EQ(parseHex("04c0808000").integer, -268435456);

    // Every truncated U29 form behind the Integer marker is rejected.
    CHECK_THROWS_CODE(parseHex("04"), ErrorCode::TruncatedInput);
    CHECK_THROWS_CODE(parseHex("0480"), ErrorCode::TruncatedInput);
    CHECK_THROWS_CODE(parseHex("04ff"), ErrorCode::TruncatedInput);
    CHECK_THROWS_CODE(parseHex("048080"), ErrorCode::TruncatedInput);
    CHECK_THROWS_CODE(parseHex(""), ErrorCode::EmptyInput);
}

TEST_CASE(Streaming_Primitive_Markers) {
    CHECK(parseHex("00").type == amf3::Type::Undefined);
    CHECK(parseHex("01").type == amf3::Type::Null);
    const amf3::Value falseValue = parseHex("02");
    CHECK(falseValue.type == amf3::Type::Boolean);
    CHECK(!falseValue.boolean);
    const amf3::Value trueValue = parseHex("03");
    CHECK(trueValue.type == amf3::Type::Boolean);
    CHECK(trueValue.boolean);

    const amf3::Value number = parseHex("053ff0000000000000");
    CHECK(number.type == amf3::Type::Double);
    CHECK(std::fabs(number.number - 1.0) < 1e-12);

    const amf3::Value zero = parseHex("050000000000000000");
    CHECK_EQ(zero.number, 0.0);

    // Unknown / reserved marker bytes are rejected (0x11 is Dictionary here).
    CHECK_THROWS_CODE(parseHex("12"), ErrorCode::UnknownMarker);
    CHECK_THROWS_CODE(parseHex("ff"), ErrorCode::UnknownMarker);
    CHECK_THROWS_CODE(parseHex("11"), ErrorCode::TruncatedInput);  // Dict header missing
}

TEST_CASE(AdobeClassic_Dialect_Primitives) {
    amf3::ParseOptions options;
    options.dialect = amf3::Dialect::AdobeClassic;

    CHECK(parseHex("00", options).type == amf3::Type::Undefined);
    CHECK(parseHex("01", options).type == amf3::Type::Null);
    CHECK(parseHex("0200", options).type == amf3::Type::Boolean);
    CHECK(!parseHex("0200", options).boolean);
    CHECK(parseHex("0201", options).boolean);
    CHECK_THROWS_CODE(parseHex("0202", options), ErrorCode::InvalidBoolean);
    CHECK_THROWS_CODE(parseHex("02", options), ErrorCode::TruncatedInput);

    CHECK_EQ(parseHex("0301", options).integer, 1);
    CHECK_EQ(parseHex("03ffffffff", options).integer, -1);
    CHECK_EQ(parseHex("03c0808000", options).integer, -268435456);

    const amf3::Value number = parseHex("043ff0000000000000", options);
    CHECK(number.type == amf3::Type::Double);
    CHECK(std::fabs(number.number - 1.0) < 1e-12);

    const amf3::Value text = parseHex("050361", options);  // String "a"
    CHECK(text.type == amf3::Type::String);
    CHECK_EQ(text.text, std::string("a"));

    CHECK_THROWS_CODE(parseHex("10", options), ErrorCode::TruncatedInput);  // Dict header
    CHECK_THROWS_CODE(parseHex("11", options), ErrorCode::UnknownMarker);    // 0x11 unused
}

TEST_CASE(Auto_Dialect_Falls_Back_To_Adobe) {
    amf3::ParseOptions autoOptions;
    autoOptions.dialect = amf3::Dialect::Auto;

    // Streaming-encoded "hello" (marker 0x06).
    const amf3::Value streamingHello = parseHex("060b68656c6c6f", autoOptions);
    CHECK(streamingHello.type == amf3::Type::String);
    CHECK_EQ(streamingHello.text, std::string("hello"));

    // AdobeClassic-encoded "hello" (marker 0x05) must be recovered by retry.
    const amf3::Value adobeHello = parseHex("050b68656c6c6f", autoOptions);
    CHECK(adobeHello.type == amf3::Type::String);
    CHECK_EQ(adobeHello.text, std::string("hello"));
}
