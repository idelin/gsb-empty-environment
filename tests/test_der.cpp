#include "test_framework.hpp"

#include <array>
#include <vector>

using namespace krb_fast;

namespace {

Bytes raw(std::initializer_list<std::uint8_t> bytes) {
    return Bytes(bytes);
}

}  // namespace

KF_TEST(der_encodes_minimal_integers) {
    CHECK(toHex(encodeInteger(5)) == "020105");
    CHECK(toHex(encodeInteger(136)) == "02020088");
    CHECK(toHex(encodeInteger(-1)) == "0201ff");
    CHECK(toHex(encodeInteger(0)) == "020100");
    CHECK(toHex(encodeUInt32(0x80000000u)) == "02050080000000");
    CHECK(toHex(encodeExplicitUInt32(3, 42)) == "a30302012a");
    CHECK(toHex(encodeExplicitInteger(0, 1)) == "a003020101");
}

KF_TEST(der_encodes_long_form_length_canonically) {
    Bytes payload(300, 0xAB);
    Bytes encoded = encodeOctetString(ByteSpan(payload));
    CHECK(encoded[0] == 0x04);
    CHECK(encoded[1] == 0x82);
    CHECK(encoded[2] == 0x01);
    CHECK(encoded[3] == 0x2C);  // 300
    CHECK(encoded.size() == 304);
    DerTlv tlv = parseStrictTop(ByteSpan(encoded));
    CHECK(tlv.tag.isUniversal(4));
    CHECK(tlv.content.size() == 300);
    CHECK(tlv.content[0] == 0xAB);
}

KF_TEST(der_accepts_well_formed_nested_sequence) {
    // SEQUENCE { [0] INTEGER 1, [1] OCTET STRING "hi" }
    Bytes inner_int = encodeExplicitInteger(0, 1);
    Bytes inner_oct = encodeExplicitOctetString(1, ByteSpan(bytesFromString("hi")));
    Bytes seq = encodeSequence({inner_int, inner_oct});
    DerTlv top = parseStrictTop(ByteSpan(seq));
    CHECK(top.tag.isUniversal(16));
    DerReader reader(top.content);
    DerTlv f0 = reader.readTlv();
    CHECK(f0.tag.isContext(0));
    CHECK(readExplicitInteger(f0) == 1);
    DerTlv f1 = reader.readTlv();
    CHECK(f1.tag.isContext(1));
    CHECK(stringFromBytes(readExplicitOctetString(f1)) == "hi");
    CHECK(reader.eof());
}

KF_TEST(der_rejects_non_minimal_length) {
    // SEQUENCE length 3 encoded as 82 00 03 (redundant leading zero octet).
    Bytes bad = raw({0x30, 0x82, 0x00, 0x03, 0x02, 0x01, 0x01});
    CHECK_THROWS_DER(parseStrictTop(ByteSpan(bad)), DerErrorCode::NonMinimalLength);
}

KF_TEST(der_rejects_short_form_length_with_long_encoding) {
    // Length 5 encoded as 81 05 is actually minimal; instead encode 5 as 82 00 05.
    Bytes bad = raw({0x30, 0x82, 0x00, 0x05, 0x02, 0x01, 0x05, 0x00, 0x00});
    CHECK_THROWS_DER(parseStrictTop(ByteSpan(bad)), DerErrorCode::NonMinimalLength);
}

KF_TEST(der_rejects_indefinite_length) {
    Bytes bad = raw({0x30, 0x80, 0x02, 0x01, 0x01, 0x00, 0x00});
    CHECK_THROWS_DER(parseStrictTop(ByteSpan(bad)), DerErrorCode::IndefiniteLength);
}

KF_TEST(der_rejects_trailing_dirty_bytes) {
    Bytes valid = encodeInteger(5);  // 02 01 05
    valid.push_back(0x00);            // trailing dirty byte
    CHECK_THROWS_DER(parseStrictTop(ByteSpan(valid)), DerErrorCode::TrailingBytes);
}

KF_TEST(der_rejects_truncated_tlv) {
    // Declares 5 content bytes but only supplies 3.
    Bytes bad = raw({0x30, 0x05, 0x02, 0x01, 0x01});
    CHECK_THROWS_DER(parseStrictTop(ByteSpan(bad)), DerErrorCode::Truncated);
}

KF_TEST(der_rejects_empty_input) {
    Bytes empty;
    CHECK_THROWS_DER(parseStrictTop(ByteSpan(empty)), DerErrorCode::EmptyInput);
}

KF_TEST(der_rejects_constructed_primitive_octet_string) {
    // Tag 0x24 = Universal class, constructed bit set, OCTET STRING number 4.
    Bytes bad = raw({0x24, 0x03, 0x0A, 0x0B, 0x0C});
    DerReader reader{ByteSpan(bad)};
    CHECK_THROWS_DER(reader.readPrimitiveUniversal(4),
                     DerErrorCode::ConstructedPrimitive);
}

KF_TEST(der_rejects_constructed_primitive_integer) {
    // Tag 0x22 = constructed INTEGER.
    Bytes bad = raw({0x22, 0x01, 0x05});
    DerReader reader{ByteSpan(bad)};
    CHECK_THROWS_DER(reader.readPrimitiveUniversal(2),
                     DerErrorCode::ConstructedPrimitive);
}

KF_TEST(der_rejects_constructed_general_string) {
    // Tag 0x3B = constructed GeneralString (27).
    Bytes bad = raw({0x3B, 0x02, 0x41, 0x42});
    DerReader reader{ByteSpan(bad)};
    DerTlv tlv = reader.readTlv();
    CHECK_THROWS_DER(readGeneralStringTlv(tlv), DerErrorCode::ConstructedPrimitive);
}

KF_TEST(der_rejects_non_minimal_integer_encoding) {
    Bytes bad_content = raw({0x00, 0x05});  // redundant leading zero for positive 5
    CHECK_THROWS_DER(decodeInteger(ByteSpan(bad_content)),
                     DerErrorCode::NonMinimalInteger);
    Bytes bad_negative = raw({0xFF, 0x80});  // redundant 0xFF for -128? value -128 minimal is 80
    CHECK_THROWS_DER(decodeInteger(ByteSpan(bad_negative)),
                     DerErrorCode::NonMinimalInteger);
}

KF_TEST(der_integer_decoder_handles_signed_values) {
    CHECK(decodeInteger(ByteSpan(raw({0x05}))) == 5);
    CHECK(decodeInteger(ByteSpan(raw({0xFF}))) == -1);
    CHECK(decodeInteger(ByteSpan(raw({0x00, 0x80}))) == 128);
    // UInt32 values with the high bit set need the DER leading-zero octet.
    CHECK(decodeUInt32(ByteSpan(raw({0x00, 0x80, 0x00, 0x00, 0x00}))) == 0x80000000u);
    CHECK_THROWS_DER(decodeUInt32(ByteSpan(raw({0x80, 0x00, 0x00, 0x00}))),
                     DerErrorCode::BadInteger);
}

KF_TEST(der_constant_time_compare) {
    Bytes a = raw({1, 2, 3, 4});
    Bytes b = raw({1, 2, 3, 4});
    Bytes c = raw({1, 2, 3, 5});
    Bytes d = raw({1, 2, 3});
    CHECK(constantTimeEqual(ByteSpan(a), ByteSpan(b)));
    CHECK(!constantTimeEqual(ByteSpan(a), ByteSpan(c)));
    CHECK(!constantTimeEqual(ByteSpan(a), ByteSpan(d)));
}

KF_TEST(der_application_and_context_wrappers_roundtrip) {
    Bytes inner = encodeSequence({encodeInteger(5)});
    Bytes app = encodeApplication(10, inner);
    CHECK(app[0] == 0x6A);  // APPLICATION 10 constructed
    DerTlv top = parseStrictTop(ByteSpan(app));
    CHECK(top.tag.isApplication(10));
    DerTlv contained = parseStrictTop(top.content);
    CHECK(contained.tag.isUniversal(16));

    Bytes ctx = encodeExplicitContext(5, inner);
    CHECK(ctx[0] == 0xA5);
    DerTlv ctx_top = parseStrictTop(ByteSpan(ctx));
    CHECK(ctx_top.tag.isContext(5));
    DerTlv ctx_inner = readExplicitInner(ctx_top.content);
    CHECK(ctx_inner.tag.isUniversal(16));
}
