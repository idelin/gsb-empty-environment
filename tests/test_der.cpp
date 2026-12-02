#include "mini_test.hpp"

#include "gsb/pkinit/der.hpp"

#include <string>
#include <vector>

using namespace gsb::pkinit;
using namespace gsb::pkinit::der;

namespace {

Bytes hexBytes(const std::string& hex) {
    Bytes out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        unsigned value = 0;
        for (char ch : hex.substr(i, 2)) {
            value <<= 4;
            if (ch >= '0' && ch <= '9') value |= static_cast<unsigned>(ch - '0');
            else if (ch >= 'a' && ch <= 'f') value |= static_cast<unsigned>(ch - 'a' + 10);
            else if (ch >= 'A' && ch <= 'F') value |= static_cast<unsigned>(ch - 'A' + 10);
            else throw std::runtime_error("bad hex");
        }
        out.push_back(static_cast<std::uint8_t>(value));
    }
    return out;
}

}  // namespace

GSB_TEST(der_tlv_roundtrip_and_nested_reader) {
    Bytes inner = encodeSequence({encodeInteger(7U), encodeUtf8String("pkinit")});
    Bytes outer = encodeSequence({encodeOctetString(inner), encodeBoolean(true)});

    Reader root{ByteView(outer)};
    Tlv rootSeq = root.expectTlv(0x30U);
    root.requireExhausted();

    Reader body(rootSeq.content);
    Tlv octet = body.expectTlv(0x04U);
    Tlv boolean = body.expectTlv(0x01U);
    body.requireExhausted();
    GSB_CHECK_EQ(boolean.content.size(), 1U);
    GSB_CHECK_EQ(boolean.content[0], 0xFFU);

    Reader innerReader(octet.content);
    Tlv innerSeq = innerReader.expectTlv(0x30U);
    Reader innerBody(innerSeq.content);
    Tlv integer = innerBody.expectTlv(0x02U);
    GSB_CHECK_EQ(Reader::decodeInteger(integer.content), 7);
    Tlv text = innerBody.expectTlv(0x0CU);
    GSB_CHECK_EQ(decodeTextString(text.content, 0x0CU), std::string("pkinit"));
    innerBody.requireExhausted();
}

GSB_TEST(der_rejects_indefinite_length) {
    Bytes indefinite{0x30U, 0x80U, 0x02U, 0x01U, 0x01U, 0x00U, 0x00U};
    Reader reader{ByteView(indefinite)};
    GSB_CHECK_THROWS(reader.readTlv());
}

GSB_TEST(der_rejects_non_minimal_length) {
    // SEQUENCE, long-form length 2 octets encoding 5 (should be short form).
    Bytes nonMinimal{0x30U, 0x82U, 0x00U, 0x05U, 0x02U, 0x01U, 0x01U, 0x00U};
    Reader reader{ByteView(nonMinimal)};
    GSB_CHECK_THROWS(reader.readTlv());
}

GSB_TEST(der_rejects_declared_length_beyond_buffer) {
    Bytes truncated{0x30U, 0x05U, 0x02U, 0x01U};
    Reader reader{ByteView(truncated)};
    GSB_CHECK_THROWS(reader.readTlv());
}

GSB_TEST(der_rejects_trailing_bytes_when_exhausted_required) {
    Bytes good = encodeSequence({encodeInteger(1U)});
    good.push_back(0x00U);
    Reader reader{ByteView(good)};
    Tlv seq = reader.expectTlv(0x30U);
    (void)seq;
    GSB_CHECK_THROWS(reader.requireExhausted("top"));
}

GSB_TEST(der_integer_two_complement) {
    Bytes negative = encodeSignedInteger(-1);
    Reader reader{ByteView(negative)};
    Tlv tlv = reader.expectTlv(0x02U);
    GSB_CHECK_EQ(Reader::decodeInteger(tlv.content), -1);

    Bytes big = encodeSignedInteger(300);
    Reader bigReader{ByteView(big)};
    Tlv bigTlv = bigReader.expectTlv(0x02U);
    GSB_CHECK_EQ(Reader::decodeInteger(bigTlv.content), 300);
}

GSB_TEST(der_x509_time_parsing) {
    Bytes utc = encodeUtcTime("240101000000Z");
    Reader utcReader{ByteView(utc)};
    Tlv utcTlv = utcReader.expectTlv(0x17U);
    GSB_CHECK_EQ(parseX509Time(utcTlv.content, 0x17U), INT64_C(1704067200));

    Bytes generalized = encodeGeneralizedTime("20300101000000Z");
    Reader genReader{ByteView(generalized)};
    Tlv genTlv = genReader.expectTlv(0x18U);
    GSB_CHECK_EQ(parseX509Time(genTlv.content, 0x18U), INT64_C(1893456000));

    Bytes bad = encodeUtcTime("24-01-01Z");
    Reader badReader{ByteView(bad)};
    Tlv badTlv = badReader.expectTlv(0x17U);
    GSB_CHECK_THROWS(parseX509Time(badTlv.content, 0x17U));
}

GSB_TEST(der_tag_matching_context_and_constructed) {
    Tag otherNameTag{0xA0U, 0U, 2U, true, false};
    GSB_CHECK(otherNameTag.matches(0xA0U));
    GSB_CHECK(!otherNameTag.matches(0x80U));
    Tag primitiveContext{0x80U, 0U, 2U, false, false};
    GSB_CHECK(primitiveContext.matches(0x80U));
    GSB_CHECK(!primitiveContext.matches(0xA0U));
    Tag universalSequence{0x30U, 16U, 0U, true, false};
    GSB_CHECK(universalSequence.matches(0x30U));
}

GSB_TEST(der_hex_helper_known_sid_blob) {
    Bytes blob = hexBytes("010500000000000515000000010000000200000003000000f4010000");
    GSB_CHECK_EQ(blob.size(), 28U);
    GSB_CHECK_EQ(blob[0], 0x01U);
    GSB_CHECK_EQ(blob[1], 0x05U);
    GSB_CHECK_EQ(blob[27], 0x00U);
}
