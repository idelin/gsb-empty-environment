#include "bpsec/asb.h"
#include "bpsec/bundle.h"
#include "bpsec/bytes.h"
#include "bpsec/eid.h"
#include "test_framework.hpp"

using namespace bpsec;

TEST_CASE(eid_ipn_matches_rfc9173_example_encoding) {
  EID source = EID::ipn(2, 1);
  CHECK_EQ(source.toString(), std::string("ipn:2.1"));
  CHECK_EQ(hexEncode(source.encodeCbor()), std::string("8202820201"));

  EID destination = EID::ipn(1, 2);
  CHECK_EQ(hexEncode(destination.encodeCbor()), std::string("8202820102"));

  CborValue encoded = cborDecode(ByteView(source.encodeCbor()));
  EID decoded = EID::decode(encoded);
  CHECK(decoded == source);
  CHECK(decoded.isIpn());
  CHECK_EQ(decoded.ipnNode, 2u);
  CHECK_EQ(decoded.ipnService, 1u);

  EID dtn = EID::dtn("//router-a/bpsec");
  CHECK_EQ(dtn.toString(), std::string("dtn://router-a/bpsec"));
  EID dtnBack = EID::decode(cborDecode(ByteView(dtn.encodeCbor())));
  CHECK(dtnBack == dtn);
}

TEST_CASE(bundle_primary_and_payload_round_trip) {
  PrimaryBlock primary;
  primary.version = 7;
  primary.processingFlags = 0;
  primary.crcType = 0;
  primary.destination = EID::ipn(1, 2);
  primary.source = EID::ipn(2, 1);
  primary.reportTo = EID::none();
  primary.creationTime = 0;
  primary.creationSequence = 40;
  primary.lifetimeMs = 1'000'000;

  Bundle bundle;
  bundle.primary = primary;
  Block payload;
  payload.type = kBlockTypePayload;
  payload.number = kPayloadBlockNumber;
  payload.controlFlags = 0;
  payload.crcType = 0;
  payload.data = hexDecode("48656c6c6f20425053656321");
  bundle.blocks.push_back(payload);

  Bytes wire = encodeBundle(bundle);
  Bundle parsed = parseBundle(ByteView(wire));
  CHECK_EQ(parsed.primary.source, primary.source);
  CHECK_EQ(parsed.primary.destination, primary.destination);
  CHECK_EQ(parsed.primary.creationSequence, 40u);
  CHECK_EQ(parsed.primary.lifetimeMs, 1'000'000u);
  CHECK_EQ(parsed.blocks.size(), 1u);
  CHECK_EQ(parsed.blocks[0].type, kBlockTypePayload);
  CHECK_EQ(parsed.blocks[0].number, 1u);
  CHECK_EQ(hexEncode(parsed.blocks[0].data),
           std::string("48656c6c6f20425053656321"));
  CHECK_EQ(encodeBundle(parsed), wire);
}

TEST_CASE(bundle_rejects_non_canonical_integer_end_to_end) {
  // Primary array header (8 fields) followed by a non-minimal version integer
  // encoded as 0x18 0x07 instead of the canonical 0x07. Pad the buffer so the
  // array length check passes and decoding reaches the integer header.
  Bytes bad = hexDecode("881807");
  bad.resize(24, 0x00);
  CHECK_THROWS(parseBundle(ByteView(bad)), CborCanonicalError);

  // Non-canonical block number inside an otherwise plausible block array.
  Bytes badBlockNumber;
  badBlockNumber.push_back(0x85);  // block array of 5
  badBlockNumber.push_back(0x01);  // type = payload
  badBlockNumber.push_back(0x19);  // uint16 form
  badBlockNumber.push_back(0x00);
  badBlockNumber.push_back(0x01);  // value 1 in non-minimal 2-byte form
  badBlockNumber.push_back(0x00);   // control flags
  badBlockNumber.push_back(0x00);   // crc type
  badBlockNumber.push_back(0x40);   // empty byte string data
  CHECK_THROWS(parseBundle(ByteView(badBlockNumber)), CborCanonicalError);
}

TEST_CASE(asb_bib_codec_with_nested_results) {
  Asb asb = Asb::bibHmac({1}, EID::ipn(2, 1), kScopeAll, kShaVariantHmac256);
  Bytes tag(32, 0xAB);
  asb.setSingleTag(tag);

  Bytes encoded = asb.encode();
  Asb decoded = parseAsb(ByteView(encoded));
  CHECK_EQ(decoded.targets.size(), 1u);
  CHECK_EQ(decoded.targets[0], 1u);
  CHECK_EQ(decoded.contextId, kCtxBibHmacSha256);
  CHECK_EQ(decoded.flags, kAsbFlagContextParametersPresent);
  CHECK(decoded.source == EID::ipn(2, 1));
  CHECK_EQ(decoded.uintParameter(kBibParamShaVariant, 0), kShaVariantHmac256);
  CHECK_EQ(decoded.uintParameter(kBibParamIntegrityScopeFlags, 0), kScopeAll);
  CHECK_EQ(decoded.resultSets.size(), 1u);
  CHECK_EQ(decoded.resultSets[0].size(), 1u);
  CHECK_EQ(decoded.resultSets[0][0].type, kSecResultTag);
  CHECK_EQ(decoded.tagResult(), tag);
  CHECK_EQ(cborEncode(cborDecode(ByteView(encoded))), encoded);
}

TEST_CASE(asb_bcb_encoding_matches_rfc9173_example_prefix) {
  // Recreate the BCB ASB field layout shown in the RFC 9173 worked example:
  // targets=[1], context=2 (BCB), flags=1, source=ipn:2.1,
  // params [1, "Twelve121212" IV][2, 1=A128GCM][4, 0=AAD scope].
  Bytes iv = Bytes(
      reinterpret_cast<const std::uint8_t*>("Twelve121212"),
      reinterpret_cast<const std::uint8_t*>("Twelve121212") + 12);
  CHECK_EQ(iv.size(), 12u);
  Asb asb = Asb::bcbAesGcm({1}, EID::ipn(2, 1), iv, kAesVariantA128Gcm, 0);
  Bytes tag = hexDecode("00112233445566778899aabbccddeeff");
  asb.setSingleTag(tag);
  Bytes encoded = asb.encode();

  std::string prefix = hexEncode(ByteView(encoded.data(), 32));
  CHECK_EQ(prefix,
           std::string("868101020182028202018382014c5477656c7665313231323132820201820400"));

  Asb decoded = parseAsb(ByteView(encoded));
  CHECK_EQ(decoded.contextId, kCtxBcbAesGcm);
  CHECK_EQ(decoded.bytesParameter(kCbcParamIv), iv);
  CHECK_EQ(decoded.uintParameter(kCbcParamAesVariant, 0), kAesVariantA128Gcm);
  CHECK_EQ(decoded.uintParameter(kCbcParamAadScopeFlags, 99), 0u);
  CHECK_EQ(decoded.tagForTarget(0), tag);
}

TEST_CASE(asb_multi_target_results_are_per_target) {
  Asb asb;
  asb.targets = {1, 5};
  asb.contextId = kCtxBcbAesGcm;
  asb.flags = kAsbFlagContextParametersPresent;
  asb.source = EID::ipn(2, 1);
  asb.parameters.push_back({kCbcParamIv, CborValue::makeBytes(Bytes(12, 0x01))});
  asb.parameters.push_back({kCbcParamAesVariant, CborValue::makeUInt(1)});
  asb.parameters.push_back({kCbcParamAadScopeFlags, CborValue::makeUInt(7)});
  asb.resultSets.push_back({{kSecResultTag, Bytes(16, 0x11)}});
  asb.resultSets.push_back({{kSecResultTag, Bytes(16, 0x22)}});

  Bytes encoded = asb.encode();
  Asb decoded = parseAsb(ByteView(encoded));
  CHECK_EQ(decoded.targets.size(), 2u);
  CHECK_EQ(decoded.resultSets.size(), 2u);
  CHECK_EQ(decoded.tagForTarget(0)[0], 0x11);
  CHECK_EQ(decoded.tagForTarget(1)[0], 0x22);
}
