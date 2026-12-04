#include "bpsec/cbor.h"
#include "bpsec/bytes.h"
#include "test_framework.hpp"

using namespace bpsec;

TEST_CASE(cbor_uint_canonical_encodings) {
  CHECK_EQ(hexEncode(cborEncodeUInt(0)), std::string("00"));
  CHECK_EQ(hexEncode(cborEncodeUInt(23)), std::string("17"));
  CHECK_EQ(hexEncode(cborEncodeUInt(24)), std::string("1818"));
  CHECK_EQ(hexEncode(cborEncodeUInt(255)), std::string("18ff"));
  CHECK_EQ(hexEncode(cborEncodeUInt(256)), std::string("190100"));
  CHECK_EQ(hexEncode(cborEncodeUInt(65535)), std::string("19ffff"));
  CHECK_EQ(hexEncode(cborEncodeUInt(65536)), std::string("1a00010000"));
  CHECK_EQ(hexEncode(cborEncodeUInt(0xffffffff)), std::string("1affffffff"));
  CHECK_EQ(hexEncode(cborEncodeUInt(0x100000000ULL)), std::string("1b0000000100000000"));
}

TEST_CASE(cbor_round_trip_structures) {
  CborValue value = CborValue::makeArray({
      CborValue::makeUInt(7),
      CborValue::makeUInt(0),
      CborValue::makeArray({CborValue::makeUInt(2),
                             CborValue::makeArray({CborValue::makeUInt(2),
                                                    CborValue::makeUInt(1)})}),
      CborValue::makeBytes(hexDecode("deadbeef")),
      CborValue::makeText("dtn://node/service"),
      CborValue::makeBool(true),
      CborValue::makeNull(),
  });
  Bytes encoded = cborEncode(value);
  CborValue decoded = cborDecode(ByteView(encoded));
  CHECK(decoded.isArray());
  CHECK_EQ(decoded.size(), 7u);
  CHECK_EQ(decoded.at(0).asUInt(), 7u);
  CHECK_EQ(decoded.at(2).at(0).asUInt(), 2u);
  CHECK_EQ(decoded.at(2).at(1).at(1).asUInt(), 1u);
  CHECK_EQ(hexEncode(decoded.at(3).asBytes()), std::string("deadbeef"));
  CHECK_EQ(decoded.at(4).asText(), std::string("dtn://node/service"));
  CHECK_EQ(decoded.at(5).asBool(), true);
  CHECK_EQ(encoded, cborEncode(decoded));
}

TEST_CASE(cbor_rejects_non_canonical_integers) {
  // value 1 encoded with the 1-byte extended head (0x18 0x01) is non-minimal.
  Bytes bad1 = hexDecode("1801");
  CHECK_THROWS(cborDecode(ByteView(bad1)), CborCanonicalError);

  // value 1 encoded as uint16 (0x19 0x0001).
  Bytes bad2 = hexDecode("190001");
  CHECK_THROWS(cborDecode(ByteView(bad2)), CborCanonicalError);

  // value 255 encoded as uint16 (0x19 0x00ff) instead of 0x18 0xff.
  Bytes bad3 = hexDecode("1900ff");
  CHECK_THROWS(cborDecode(ByteView(bad3)), CborCanonicalError);

  // value 1 encoded as uint32.
  Bytes bad4 = hexDecode("1a00000001");
  CHECK_THROWS(cborDecode(ByteView(bad4)), CborCanonicalError);

  // value 1 encoded as uint64.
  Bytes bad5 = hexDecode("1b0000000000000001");
  CHECK_THROWS(cborDecode(ByteView(bad5)), CborCanonicalError);

  // Canonical equivalents must decode.
  CHECK_EQ(cborDecode(ByteView(hexDecode("01"))).asUInt(), 1u);
  CHECK_EQ(cborDecode(ByteView(hexDecode("18ff"))).asUInt(), 255u);
  CHECK_EQ(cborDecode(ByteView(hexDecode("190100"))).asUInt(), 256u);
}

TEST_CASE(cbor_rejects_trailing_and_indefinite) {
  Bytes trailing = hexDecode("0102");
  CHECK_THROWS(cborDecode(ByteView(trailing)), CborError);

  Bytes indefiniteArray = hexDecode("9f0102ff");
  CHECK_THROWS(cborDecode(ByteView(indefiniteArray)), CborError);

  Bytes map = hexDecode("a10102");
  CHECK_THROWS(cborDecode(ByteView(map)), CborError);
}

TEST_CASE(cbor_reader_sequence_of_arrays) {
  // Simulates a bundle byte stream: two concatenated CBOR arrays.
  Bytes stream;
  Bytes a = cborEncode(CborValue::makeArray({CborValue::makeUInt(7), CborValue::makeUInt(0)}));
  Bytes b = cborEncode(CborValue::makeArray(
      {CborValue::makeUInt(1), CborValue::makeUInt(1), CborValue::makeUInt(0),
       CborValue::makeUInt(0), CborValue::makeBytes(hexDecode("010203"))}));
  stream.insert(stream.end(), a.begin(), a.end());
  stream.insert(stream.end(), b.begin(), b.end());

  CborReader reader(ByteView(stream), true);
  CborValue first = reader.readValue();
  CborValue second = reader.readValue();
  CHECK(reader.exhausted());
  CHECK_EQ(first.at(0).asUInt(), 7u);
  CHECK_EQ(second.at(4).asBytes().size(), 3u);
}
