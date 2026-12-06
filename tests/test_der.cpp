#include "test_framework.hpp"

#include "cmc_verify/der.hpp"
#include "cmc_verify/oid.hpp"

using namespace cmc_verify;
using namespace cmc_verify::der;

namespace {

Bytes bytes(std::initializer_list<unsigned char> values) {
  return Bytes(values.begin(), values.end());
}

Result<Oid> parseOidHex(const std::string& hex) {
  const Bytes content = hexDecode(hex);
  return Oid::parseContent(ByteSpan(content.data(), content.size()));
}

}  // namespace

TEST(der_writer_produces_canonical_lengths) {
  Writer w;
  w.writeTlv(kTagSequence, Bytes{0x02, 0x01, 0x01});
  CHECK_HEX_EQ(w.data(), "3003020101");

  Bytes big(300, 0xAB);
  Writer w2;
  w2.writeTlv(kTagOctetString, big);
  // 04 82 01 2c + 300 content bytes
  CHECK_EQ(w2.data()[0], 0x04);
  CHECK_EQ(w2.data()[1], 0x82);
  CHECK_EQ(w2.data()[2], 0x01);
  CHECK_EQ(w2.data()[3], 0x2c);
  CHECK_EQ(w2.data().size(), 4u + 300u);

  Writer integer;
  integer.writeInteger(0);
  CHECK_HEX_EQ(integer.data(), "020100");
  Writer positiveHigh;
  positiveHigh.writeInteger(0x80);
  CHECK_HEX_EQ(positiveHigh.data(), "02020080");
}

TEST(der_reader_parses_nested_tlv_and_views) {
  const Bytes der = bytes({0x30, 0x0a, 0x02, 0x01, 0x01, 0x04, 0x05,
                           'h', 'e', 'l', 'l', 'o'});
  Reader r(ByteSpan(der.data(), der.size()));
  const Tlv outer = r.readTlv();
  CHECK(outer.tag.is(kTagSequence));
  CHECK_EQ(outer.contentLength, 10u);
  r.requireEof();

  Reader body(outer.content);
  const Tlv integer = body.readTlv();
  CHECK(integer.tag.is(kTagInteger));
  CHECK_HEX_EQ(Bytes(integer.content.begin(), integer.content.end()), "01");
  const Tlv octets = body.readTlv();
  CHECK(octets.tag.is(kTagOctetString));
  CHECK_EQ(std::string(reinterpret_cast<const char*>(octets.content.data()),
                       octets.content.size()),
           "hello");
  body.requireEof();
}

TEST(der_rejects_indefinite_length) {
  // SEQUENCE with BER indefinite length, terminated by EOC.
  const Bytes der = bytes({0x30, 0x80, 0x02, 0x01, 0x01, 0x00, 0x00});
  Reader r(ByteSpan(der.data(), der.size()));
  CHECK_THROWS_CODE(r.readTlv(), CmcError::IndefiniteLength);
}

TEST(der_rejects_non_minimal_length) {
  // 3 content octets encoded with long form 82 00 03 instead of short 03.
  const Bytes der = bytes({0x30, 0x82, 0x00, 0x03, 0x02, 0x01, 0x01});
  Reader r(ByteSpan(der.data(), der.size()));
  CHECK_THROWS_CODE(r.readTlv(), CmcError::NonMinimalLength);

  // Long form with a leading zero in the length value.
  const Bytes der2 = bytes({0x30, 0x81, 0x00});
  Reader r2(ByteSpan(der2.data(), der2.size()));
  CHECK_THROWS_CODE(r2.readTlv(), CmcError::NonMinimalLength);
}

TEST(der_rejects_length_out_of_bounds) {
  // Declares 0x0100 = 256 content octets but only 3 remain.
  const Bytes der = bytes({0x30, 0x82, 0x01, 0x00, 0x02, 0x01, 0x01});
  Reader r(ByteSpan(der.data(), der.size()));
  CHECK_THROWS_CODE(r.readTlv(), CmcError::LengthOutOfBounds);

  // Truncated length octets.
  const Bytes der2 = bytes({0x30, 0x82, 0x01});
  Reader r2(ByteSpan(der2.data(), der2.size()));
  CHECK_THROWS_CODE(r2.readTlv(), CmcError::Truncated);
}

TEST(der_rejects_trailing_bytes) {
  const Bytes der = bytes({0x30, 0x03, 0x02, 0x01, 0x01, 0x99});
  Reader r(ByteSpan(der.data(), der.size()));
  const Tlv outer = r.readTlv();
  CHECK_EQ(outer.totalLength, 5u);
  CHECK_THROWS_CODE(r.requireEof(), CmcError::TrailingBytes);
}

TEST(der_rejects_non_canonical_integer) {
  CHECK_THROWS_CODE(validateCanonicalInteger(Bytes{0x00, 0x01}),
                    CmcError::NonCanonicalInteger);
  CHECK_THROWS_CODE(validateCanonicalInteger(Bytes{}),
                    CmcError::NonCanonicalInteger);
  validateCanonicalInteger(Bytes{0x80});  // negative-looking but valid minimal
  validateCanonicalInteger(Bytes{0x00, 0x80});  // positive > 2^7 needs lead zero
}

TEST(oid_known_cmc_and_algorithm_oids) {
  CHECK_EQ(oids::transactionId().dotted(), "1.3.6.1.5.5.7.7.5");
  CHECK_EQ(oids::senderNonce().dotted(), "1.3.6.1.5.5.7.7.6");
  CHECK_EQ(oids::recipientNonce().dotted(), "1.3.6.1.5.5.7.7.7");
  CHECK_EQ(oids::regInfo().dotted(), "1.3.6.1.5.5.7.7.18");
  CHECK_EQ(oids::popLinkRandom().dotted(), "1.3.6.1.5.5.7.7.22");
  CHECK_EQ(oids::popLinkWitnessV2().dotted(), "1.3.6.1.5.5.7.7.33");
  CHECK_EQ(oids::identityProofV2().dotted(), "1.3.6.1.5.5.7.7.34");
  CHECK_EQ(oids::sha256().dotted(), "2.16.840.1.101.3.4.2.1");
  CHECK_EQ(oids::hmacSha256().dotted(), "1.2.840.113549.2.9");
  CHECK_EQ(oids::sha1().dotted(), "1.3.14.3.2.26");
  CHECK_EQ(oids::hmacSha1().dotted(), "1.2.840.113549.2.7");
}

TEST(oid_der_encoding_matches_standard_bytes) {
  CHECK_HEX_EQ(oids::identityProofV2().encodeContent(), "2b06010505070722");
  CHECK_HEX_EQ(oids::popLinkWitnessV2().encodeContent(), "2b06010505070721");
  CHECK_HEX_EQ(oids::sha256().encodeContent(), "608648016503040201");
  CHECK_HEX_EQ(oids::hmacSha256().encodeContent(), "2a864886f70d0209");
  CHECK_HEX_EQ(oids::transactionId().encodeContent(), "2b06010505070705");
}

TEST(oid_decode_encode_roundtrip) {
  const std::string dotted = "1.3.6.1.5.5.7.7.34";
  const Oid oid = Oid::fromDotted(dotted);
  const Bytes encoded = oid.encodeContent();
  Result<Oid> decoded = Oid::parseContent(ByteSpan(encoded.data(), encoded.size()));
  CHECK(decoded.ok());
  CHECK_EQ(decoded->dotted(), dotted);
  CHECK(decoded->operator==(oid));
}

TEST(oid_rejects_malformed_content) {
  CHECK(!parseOidHex("").ok());
  // Non-minimal base-128 arc: 0x80 0x01 decodes to 1 but should be 0x01.
  CHECK(!parseOidHex("2b800106").ok());
  // Truncated continuation.
  CHECK(!parseOidHex("2b86").ok());
}
