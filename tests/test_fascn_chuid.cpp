#include "fixtures.hpp"

using namespace pivguard;
using namespace pivtest;

PIV_TEST(fascn_constants_and_digit_code_table) {
    CHECK_EQ(FascnCodec::encodeDigitCode(0), Byte(0b00001));
    CHECK_EQ(FascnCodec::encodeDigitCode(1), Byte(0b10000));
    CHECK_EQ(FascnCodec::encodeDigitCode(9), Byte(0b10011));
    CHECK(FascnCodec::hasOddParity(kFascnStartSentinel));
    CHECK(FascnCodec::hasOddParity(kFascnFieldSeparator));
    CHECK(FascnCodec::hasOddParity(kFascnEndSentinel));

    for (int digit = 0; digit <= 9; ++digit) {
        int decoded = -1;
        CHECK(FascnCodec::decodeDigitCode(FascnCodec::encodeDigitCode(digit), decoded));
        CHECK_EQ(decoded, digit);
    }
    int ignored = 0;
    CHECK(!FascnCodec::decodeDigitCode(0b10001, ignored));  // even parity
    CHECK(!FascnCodec::decodeDigitCode(0b00000, ignored));  // even parity / digit 0? code 0 invalid
}

PIV_TEST(fascn_valid_canonical_roundtrip) {
    const ValidChuid fixture = makeValidChuid();
    FascnInfo info;
    CHECK_OK(FascnCodec::validate(fixture.fascn.data(), fixture.fascn.size(), &info));
    CHECK(info.fullyValid());
    CHECK(info.startSentinelOk);
    CHECK(info.endSentinelOk);
    CHECK(info.separatorsOk);
    CHECK(info.perCharacterParityOk);
    CHECK(info.lrcOk);
    CHECK_EQ(info.dataDigits,
             std::string("1234") + "567890" + "12345678901234" + "0001" + "0002");
    CHECK_EQ(info.codes[0], kFascnStartSentinel);
    CHECK_EQ(info.codes[38], kFascnEndSentinel);
    CHECK_EQ(info.codes[39], FascnCodec::computeLrcCode(info.codes));
}

PIV_TEST(fascn_parity_tamper_rejected) {
    const ValidChuid fixture = makeValidChuid();
    Bytes tampered = fixture.fascn;
    tampered[0] ^= 0x01;  // flip one bit of the first 5-bit character

    FascnInfo info;
    CHECK_CODE(FascnCodec::validate(tampered.data(), tampered.size(), &info),
              ErrorCode::FascnParity);
    CHECK(!info.perCharacterParityOk);

    // The same tamper inside a CHUID must be rejected at the FASC-N gate,
    // before any signature check.
    const Bytes chuid = buildChuidTlv(tampered, fixture.guid, fixture.expiry,
                                      fixture.issuerKey);
    ChuidDocument document;
    CHECK_CODE(verifyChuid(chuid, chuidVerifier(fixture.issuerKey), 20300601,
                           &document),
              ErrorCode::FascnParity);
}

PIV_TEST(fascn_lrc_tamper_with_valid_parity_rejected) {
    const ValidChuid fixture = makeValidChuid();
    std::array<Byte, kFascnLength> raw{};
    std::copy(fixture.fascn.begin(), fixture.fascn.end(), raw.begin());
    std::array<Byte, kFascnCharacterCount> codes = FascnCodec::unpackCodes(raw);

    // Replace the agency first digit '1' code with the valid '2' digit code.
    // Per-character parity stays odd and all sentinels stay intact, so only the
    // LRC can detect the mutation.
    CHECK_EQ(codes[1], FascnCodec::encodeDigitCode(1));
    codes[1] = FascnCodec::encodeDigitCode(2);
    const std::array<Byte, kFascnLength> tampered = FascnCodec::packCodes(codes);

    FascnInfo info;
    VerifyResult result = FascnCodec::validate(tampered.data(), tampered.size(), &info);
    CHECK_CODE(result, ErrorCode::FascnLrc);
    CHECK(info.perCharacterParityOk);
    CHECK(info.startSentinelOk);
    CHECK(info.lrcOk == false);
}

PIV_TEST(fascn_wrong_length_rejected) {
    const Bytes tooShort(24, 0x00);
    CHECK_CODE(FascnCodec::validate(tooShort.data(), tooShort.size()),
              ErrorCode::FascnLength);
    const Bytes tooLong(26, 0x00);
    CHECK_CODE(FascnCodec::validate(tooLong.data(), tooLong.size()),
              ErrorCode::FascnLength);
}

PIV_TEST(fascn_start_sentinel_tamper_rejected) {
    const ValidChuid fixture = makeValidChuid();
    std::array<Byte, kFascnLength> raw{};
    std::copy(fixture.fascn.begin(), fixture.fascn.end(), raw.begin());
    std::array<Byte, kFascnCharacterCount> codes = FascnCodec::unpackCodes(raw);
    codes[0] = kFascnEndSentinel;  // replace SS with a different odd code
    const std::array<Byte, kFascnLength> tampered = FascnCodec::packCodes(codes);
    CHECK_CODE(FascnCodec::validate(tampered.data(), tampered.size()),
              ErrorCode::FascnStartSentinel);
}

PIV_TEST(chuid_valid_verifies_with_injected_callback) {
    const ValidChuid fixture = makeValidChuid();
    ChuidDocument document;
    VerifyResult result = verifyChuid(fixture.chuidTlv,
                                     chuidVerifier(fixture.issuerKey), 20300601,
                                     &document);
    CHECK_OK(result);
    CHECK_EQ(document.guid, fixture.guid);
    CHECK_EQ(document.expiryAscii, std::string("20301231"));
    CHECK_EQ(document.expiryYyyymmdd, 20301231u);
    CHECK_EQ(document.agencyCode, std::string("1234"));
    CHECK_EQ(document.systemCode, std::string("567890"));
    CHECK_EQ(document.credentialNumber, std::string("12345678901234"));
    // Signed region is the canonical concatenation of exactly the 30/34/35 TLVs;
    // the structural parse below proves 3E is excluded.
    BerTlvNode regionRoot;
    // The region is a concatenation of exactly three TLVs.
    std::vector<BerTlvNode> regionNodes;
    CHECK_OK(BerTlvNode::parseSequence(document.canonicalSignedRegion, regionNodes));
    CHECK_EQ(regionNodes.size(), 3u);
    CHECK_EQ(regionNodes[0].tag, kTagFascn);
    CHECK_EQ(regionNodes[1].tag, kTagGuid);
    CHECK_EQ(regionNodes[2].tag, kTagExpiry);
}

PIV_TEST(chuid_expired_rejected) {
    ValidChuid fixture = makeValidChuid();
    fixture.expiry = "20200101";
    fixture.chuidTlv = buildChuidTlv(fixture.fascn, fixture.guid,
                                     fixture.expiry, fixture.issuerKey);

    CHECK_CODE(verifyChuid(fixture.chuidTlv,
                           chuidVerifier(fixture.issuerKey), 20261203),
              ErrorCode::ChuidExpired);

    // Boundary: expiration day itself is still valid.
    CHECK_OK(verifyChuid(fixture.chuidTlv, chuidVerifier(fixture.issuerKey), 20200101));
    // One day after expiry is rejected.
    CHECK_CODE(verifyChuid(fixture.chuidTlv, chuidVerifier(fixture.issuerKey), 20200102),
              ErrorCode::ChuidExpired);
}

PIV_TEST(chuid_bad_expiry_date_rejected) {
    const ValidChuid fixture = makeValidChuid();
    for (const std::string& bad : {"20301301", "20260230", "203001", "abcdefgh"}) {
        const Bytes chuid = buildChuidTlv(fixture.fascn, fixture.guid, bad,
                                          fixture.issuerKey);
        ChuidDocument badDocument;
        CHECK_CODE(parseChuid(chuid, badDocument), ErrorCode::ChuidBadExpiry);
    }
}

PIV_TEST(chuid_signature_wrong_key_rejected) {
    const ValidChuid fixture = makeValidChuid();
    // Verifier bound to a different issuer key than the fixture signer.
    CHECK_CODE(verifyChuid(fixture.chuidTlv, chuidVerifier(0x11), 20300601),
              ErrorCode::SignatureRejected);
}

PIV_TEST(chuid_missing_callback_rejected) {
    const ValidChuid fixture = makeValidChuid();
    ChuidSignatureVerifier empty;
    CHECK_CODE(verifyChuid(fixture.chuidTlv, empty, 20300601),
              ErrorCode::SignatureCallbackMissing);
}

PIV_TEST(chuid_duplicate_guid_field_rejected) {
    const ValidChuid fixture = makeValidChuid();
    const Bytes dupGuid = bytesFromHex("FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF");
    Bytes inner = BerTlvNode::encodeTlv(kTagFascn, fixture.fascn) +
                  BerTlvNode::encodeTlv(kTagGuid, fixture.guid) +
                  BerTlvNode::encodeTlv(kTagGuid, dupGuid) +
                  BerTlvNode::encodeTlv(kTagExpiry,
                                        Bytes(fixture.expiry.data(),
                                              fixture.expiry.data() + 8)) +
                  BerTlvNode::encodeTlv(kTagChuidSignature,
                                        testMac(buildChuidSignedRegion(
                                                    fixture.fascn, fixture.guid,
                                                    fixture.expiry),
                                                fixture.issuerKey));
    const Bytes chuid = BerTlvNode::encodeTlv(kTagChuid, inner);
    ChuidDocument document;
    CHECK_CODE(parseChuid(chuid, document), ErrorCode::ChuidDuplicateField);
}

PIV_TEST(chuid_non_minimal_length_injection_rejected) {
    const ValidChuid fixture = makeValidChuid();
    // Craft the 0x30 FASC-N TLV with a non-minimal length encoding 81 19
    // (length 25 must be the short form 19).
    Bytes inner;
    inner.push_back(kTagFascn);
    inner.push_back(0x81);
    inner.push_back(static_cast<Byte>(fixture.fascn.size()));  // 0x19
    inner.insert(inner.end(), fixture.fascn.begin(), fixture.fascn.end());
    inner += BerTlvNode::encodeTlv(kTagGuid, fixture.guid);
    inner += BerTlvNode::encodeTlv(kTagExpiry,
                                  Bytes(fixture.expiry.data(),
                                        fixture.expiry.data() + 8));
    inner += BerTlvNode::encodeTlv(kTagChuidSignature, Bytes{0x01, 0x02});
    const Bytes chuid = BerTlvNode::encodeTlv(kTagChuid, inner);
    ChuidDocument document;
    CHECK_CODE(parseChuid(chuid, document), ErrorCode::BerNonMinimalLength);
}

PIV_TEST(chuid_wrong_root_tag_rejected) {
    const ValidChuid fixture = makeValidChuid();
    BerTlvNode root;
    CHECK_OK(BerTlvNode::parse(fixture.chuidTlv, root));
    // A CHUID body whose root is not 53 is rejected.
    const Bytes wrongRoot = BerTlvNode::encodeTlv(0x30, fixture.fascn);
    ChuidDocument document;
    CHECK_CODE(parseChuid(wrongRoot, document), ErrorCode::ChuidNotContainer);
}

PIV_TEST(chuid_tampered_guid_breaks_signature_binding) {
    const ValidChuid fixture = makeValidChuid();
    Bytes tamperedGuid = fixture.guid;
    tamperedGuid[0] ^= 0xFF;  // structurally valid 16-byte GUID, but region changes

    // Keep the ORIGINAL 3E signature (computed over the original 30/34/35
    // region) but splice in the tampered GUID. This is the binding attack:
    // FASC-N and dates stay valid, yet the canonical signed region changed.
    const Bytes originalRegion =
        buildChuidSignedRegion(fixture.fascn, fixture.guid, fixture.expiry);
    const Bytes originalSignature = testMac(originalRegion, fixture.issuerKey);
    const Bytes expiryBytes(fixture.expiry.data(), fixture.expiry.data() + 8);
    Bytes inner = BerTlvNode::encodeTlv(kTagFascn, fixture.fascn) +
                  BerTlvNode::encodeTlv(kTagGuid, tamperedGuid) +
                  BerTlvNode::encodeTlv(kTagExpiry, expiryBytes) +
                  BerTlvNode::encodeTlv(kTagChuidSignature, originalSignature);
    const Bytes chuid = BerTlvNode::encodeTlv(kTagChuid, inner);
    CHECK_CODE(verifyChuid(chuid, chuidVerifier(fixture.issuerKey), 20300601),
              ErrorCode::SignatureRejected);
}
