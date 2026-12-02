#include "spdmv_test.hpp"

#include <array>
#include <cstring>

#include "spdmv/spdmv.hpp"

using namespace spdmv;

static std::array<uint8_t, NONCE_SIZE> patternNonce(uint8_t seed) {
    std::array<uint8_t, NONCE_SIZE> nonce{};
    for (size_t i = 0; i < NONCE_SIZE; ++i) nonce[i] = static_cast<uint8_t>(seed + i * 7);
    return nonce;
}

SPDMV_TEST(endian_little_endian_codec) {
    uint8_t buf[8] = {0};
    leWrite16(buf, 0x1234);
    CHECK_EQ(buf[0], 0x34);
    CHECK_EQ(buf[1], 0x12);
    CHECK_EQ(leRead16(buf), 0x1234u);

    leWrite24(buf, 0x010203u);
    CHECK_EQ(buf[0], 0x03);
    CHECK_EQ(buf[1], 0x02);
    CHECK_EQ(buf[2], 0x01);
    CHECK_EQ(leRead24(buf), 0x010203u);

    leWrite32(buf, 0xA1B2C3D4u);
    CHECK_EQ(buf[0], 0xD4);
    CHECK_EQ(buf[3], 0xA1);
    CHECK_EQ(leRead32(buf), 0xA1B2C3D4u);

    CHECK_TRUE(exactlyOneBit(0x00000001u));
    CHECK_TRUE(exactlyOneBit(0x00000100u));
    CHECK_FALSE(exactlyOneBit(0x00000000u));
    CHECK_FALSE(exactlyOneBit(0x00000003u));
    CHECK_EQ(popcount32(0b10110101u), 5u);
}

SPDMV_TEST(header_parse_and_truncation) {
    Bytes header = {SPDM_VER_1_2, CODE_GET_VERSION, 0xAA, 0xBB};
    MessageHeader parsed{};
    CHECK_STATUS_OK(readHeader(header, parsed));
    CHECK_EQ(parsed.spdmVersion, SPDM_VER_1_2);
    CHECK_EQ(parsed.requestResponseCode, CODE_GET_VERSION);
    CHECK_EQ(parsed.param1, 0xAA);
    CHECK_EQ(parsed.param2, 0xBB);

    Bytes tooShort = {SPDM_VER_1_2, CODE_GET_VERSION, 0};
    CHECK_ERROR_CODE(readHeader(tooShort, parsed), Truncated);
    CHECK_ERROR_CODE(readHeader(nullptr, 0, parsed), Truncated);
}

SPDMV_TEST(version_response_roundtrip_and_reserved) {
    std::vector<uint8_t> versions = {SPDM_VER_1_0, SPDM_VER_1_1, SPDM_VER_1_2};
    Bytes msg = buildVersionResponse(SPDM_HEADER_VERSION_NEGOTIATION, versions);
    CHECK_EQ(msg.size(), 8u);  // 4 header + count + 3 entries

    VersionResponse parsed;
    CHECK_STATUS_OK(parseVersionResponse(msg, parsed));
    CHECK_EQ(parsed.versionEntryCount, 3);
    CHECK_EQ(parsed.versions, versions);

    // Non-zero reserved Param1 must be rejected.
    Bytes bad = msg;
    bad[2] = 0x01;
    VersionResponse badParsed;
    CHECK_ERROR_CODE(parseVersionResponse(bad, badParsed), ReservedBitsSet);

    // Count/length mismatch.
    Bytes mismatch = msg;
    mismatch[4] = 4;  // claims 4 entries but only 3 bytes follow
    CHECK_ERROR_CODE(parseVersionResponse(mismatch, badParsed), LengthMismatch);

    // Empty advertised list.
    Bytes empty = buildVersionResponse(SPDM_HEADER_VERSION_NEGOTIATION, {});
    CHECK_ERROR_CODE(parseVersionResponse(empty, badParsed), VersionEmpty);
}

SPDMV_TEST(version_intersection_selection) {
    uint8_t selected = 0;
    CHECK_STATUS_OK(selectCommonVersion({SPDM_VER_1_2, SPDM_VER_1_1},
                                        {SPDM_VER_1_0, SPDM_VER_1_1}, selected));
    CHECK_EQ(selected, SPDM_VER_1_1);

    CHECK_ERROR_CODE(selectCommonVersion({SPDM_VER_1_2}, {SPDM_VER_1_0}, selected),
                     VersionNotIntersection);
}

SPDMV_TEST(capabilities_parse_and_reserved_checks) {
    const uint32_t flags = CAP_CERT | CAP_CHAL | CAP_MEAS | CAP_ENCRYPT |
                           CAP_MAC | CAP_KEY_EX | CAP_HANDSHAKE_IN_CLEAR;
    Bytes msg = buildCapabilitiesResponse(SPDM_VER_1_2, 20, flags, 4096, 8192);
    CHECK_EQ(msg.size(), CAP_MSG_V12_SIZE);

    CapabilitiesResponse parsed;
    CHECK_STATUS_OK(parseCapabilitiesResponse(msg, parsed));
    CHECK_EQ(parsed.flags, flags);
    CHECK_EQ(parsed.ctExponent, 20);
    CHECK_TRUE(parsed.hasTransferSizes);
    CHECK_EQ(parsed.dataTransferSize, 4096u);
    CHECK_EQ(parsed.maxSpdmMessageSize, 8192u);

    Bytes badReserved = msg;
    badReserved[CAP_MSG_OFFSET_RESERVED0] = 0x01;
    CapabilitiesResponse tmp;
    CHECK_ERROR_CODE(parseCapabilitiesResponse(badReserved, tmp), ReservedBitsSet);

    Bytes badReserved16 = msg;
    badReserved16[CAP_MSG_OFFSET_RESERVED16] = 0x01;
    CHECK_ERROR_CODE(parseCapabilitiesResponse(badReserved16, tmp), ReservedBitsSet);

    Bytes badParam = msg;
    badParam[2] = 0x01;
    CHECK_ERROR_CODE(parseCapabilitiesResponse(badParam, tmp), ReservedBitsSet);

    Bytes badLength = msg;
    badLength.pop_back();
    CHECK_ERROR_CODE(parseCapabilitiesResponse(badLength, tmp), LengthMismatch);

    // Base 12-byte form is accepted.
    Bytes base = buildCapabilitiesResponse(SPDM_VER_1_2, 12, flags);
    base.resize(CAP_MSG_BASE_SIZE);
    CHECK_STATUS_OK(parseCapabilitiesResponse(base, tmp));
    CHECK_FALSE(tmp.hasTransferSizes);
}

SPDMV_TEST(algorithms_message_roundtrip) {
    AlgorithmOffer offer = defaultAlgorithmOffer();
    Bytes req = buildNegotiateAlgorithmsRequest(SPDM_VER_1_2, offer);
    AlgorithmsMessage reqParsed;
    CHECK_STATUS_OK(parseAlgorithmsMessage(req, reqParsed));
    CHECK_EQ(reqParsed.numberOfAlgorithms, 3);
    CHECK_EQ(reqParsed.baseAsymAlgo, offer.baseAsym);
    CHECK_EQ(reqParsed.baseHashAlgo, offer.baseHash);
    CHECK_EQ(reqParsed.dheMask, offer.dhe);
    CHECK_EQ(reqParsed.aeadMask, offer.aead);
    CHECK_EQ(reqParsed.keyScheduleMask, offer.keySchedule);

    Bytes rsp = buildAlgorithmsResponse(SPDM_VER_1_2, ASYM_ECDSA_P256,
                                       HASH_SHA256, DHE_SECP256R1,
                                       AEAD_AES_128_GCM, KEY_SCHEDULE_HMAC_HASH);
    AlgorithmsMessage rspParsed;
    CHECK_STATUS_OK(parseAlgorithmsMessage(rsp, rspParsed));
    AlgorithmReport report;
    CHECK_STATUS_OK(validateAlgorithmSelection(rspParsed, offer, &report));
    CHECK_EQ(report.selectedBaseHash, HASH_SHA256);
    CHECK_EQ(report.selectedDhe, DHE_SECP256R1);
}

SPDMV_TEST(measurements_parse_strips_signature) {
    Bytes record;
    Bytes value1 = {0xAA, 0xBB, 0xCC, 0xDD};
    Bytes block1 = buildMeasurementBlock(DMTF_MEASUREMENT_SPECIFICATION, 1,
                                         value1.data(), value1.size());
    Bytes value2(40, 0x5A);
    Bytes block2 = buildMeasurementBlock(DMTF_MEASUREMENT_SPECIFICATION, 2,
                                         value2.data(), value2.size());
    appendBytes(record, block1);
    appendBytes(record, block2);

    Bytes signature(64, 0x7E);  // ECDSA P-256 raw signature size
    Bytes msg = buildMeasurementsResponse(SPDM_VER_1_2, 2, record, signature);

    MeasurementsResponse parsed;
    CHECK_STATUS_OK(parseMeasurementsResponse(msg, signature.size(), parsed));
    CHECK_EQ(parsed.numberOfBlocks, 2);
    CHECK_EQ(parsed.measurementRecordLength, record.size());
    CHECK_EQ(parsed.measurementRecord, record);
    CHECK_EQ(parsed.signature, signature);
    CHECK_EQ(parsed.blocks.size(), 2u);
    CHECK_EQ(parsed.blocks[0].measurementIndex, 1);
    CHECK_EQ(parsed.blocks[0].measurementValueSize, 4u);
    CHECK_EQ(parsed.blocks[0].measurementValue, value1);
    CHECK_EQ(parsed.blocks[1].measurementIndex, 2);
    CHECK_EQ(parsed.blocks[1].measurementValueSize, 40u);
    CHECK_EQ(parsed.blocks[1].measurementValue, value2);

    // Wrong expected signature size -> length mismatch.
    MeasurementsResponse bad;
    CHECK_ERROR_CODE(parseMeasurementsResponse(msg, 48, bad), LengthMismatch);

    // No-signature form.
    Bytes unsignedMsg = buildMeasurementsResponse(SPDM_VER_1_2, 2, record, {});
    MeasurementsResponse unsignedParsed;
    CHECK_STATUS_OK(parseMeasurementsResponse(unsignedMsg, 0, unsignedParsed));
    CHECK_TRUE(unsignedParsed.signature.empty());
    CHECK_EQ(unsignedParsed.blocks.size(), 2u);
}

SPDMV_TEST(key_exchange_and_finish_roundtrip) {
    auto nonce = patternNonce(0x10);
    Bytes summary(48, 0x11);
    Bytes dhe(97, 0x22);  // SECP384R1 share size
    Bytes sig(96, 0x33);

    Bytes kexReq = buildKeyExchangeRequest(SPDM_VER_1_2, nonce.data(),
                                           summary.data(), summary.size(),
                                           dhe.data(), dhe.size());
    CHECK_EQ(kexReq.size(), 4u + 32u + 48u + 97u);

    Bytes kexRsp = buildKeyExchangeRsp(SPDM_VER_1_2, nonce.data(),
                                       summary.data(), summary.size(),
                                       dhe.data(), dhe.size(), sig);
    KeyExchangeRsp parsedKex;
    CHECK_STATUS_OK(parseKeyExchangeRsp(kexRsp, 48, 97, 96, parsedKex));
    CHECK_EQ(std::memcmp(parsedKex.responderNonce, nonce.data(), NONCE_SIZE), 0);
    CHECK_EQ(parsedKex.measurementSummaryHash, summary);
    CHECK_EQ(parsedKex.dheData, dhe);
    CHECK_EQ(parsedKex.signature, sig);

    Bytes finish = buildFinishRequest(SPDM_VER_1_2, sig);
    CHECK_EQ(finish.size(), 4u + 96u);
    Bytes verify(48, 0x44);
    Bytes finishRsp = buildFinishRsp(SPDM_VER_1_2, verify);
    FinishRsp parsedFinish;
    CHECK_STATUS_OK(parseFinishRsp(finishRsp, 48, parsedFinish));
    CHECK_EQ(parsedFinish.verifyData, verify);
    CHECK_ERROR_CODE(parseFinishRsp(finishRsp, 32, parsedFinish), LengthMismatch);
}
