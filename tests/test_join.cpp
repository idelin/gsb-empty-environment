#include "test_helpers.hpp"

using namespace lorawan11;
using namespace ltest;

// 1.1 JoinAccept message used by the OpenSSL oracle vector (18 bytes,
// MHDR + JoinNonce(3) + JoinEUI(8) + DevAddr(4) + DLSettings + RxDelay).
static const char* kV11MessageHex =
    "2033221111223344556677880d0c0b0a0001";

TEST_CASE("parse LoRaWAN 1.1 JoinAccept with JoinEUI layout") {
    std::vector<uint8_t> frame = fromHex(kV11MessageHex);
    frame = withMic(frame, micFromHex("45056638"));
    CHECK_EQ(frame.size(), 22u);

    const JoinAcceptParseResult result = parseJoinAccept(frame);
    CHECK(result.ok());
    if (!result.ok()) return;
    const JoinAcceptInfo& info = result.info;
    CHECK_EQ(info.version, ProtocolVersion::V1_1);
    CHECK(info.v11Layout);
    CHECK_HEX_EQ(std::vector<uint8_t>(info.nonce, info.nonce + 3), "332211");
    CHECK_HEX_EQ(std::vector<uint8_t>(info.identity, info.identity + 8),
                 "1122334455667788");
    CHECK_EQ(info.devAddr, 0x0a0b0c0du);
    CHECK_EQ(info.dlSettings, 0x00u);
    CHECK_EQ(info.rxDelay, 0x01u);
    CHECK_EQ(info.cfList.size(), 0u);
    CHECK_EQ(info.mic.size(), 4u);
    CHECK_EQ(info.message.size(), 18u);

    // Explicit-version parser agrees.
    CHECK(parseJoinAcceptAs(frame, ProtocolVersion::V1_1).ok());
    CHECK_EQ(parseJoinAcceptAs(frame, ProtocolVersion::V1_0_4).status,
             Status::BadJoinAcceptLayout);
}

TEST_CASE("parse LoRaWAN 1.1 JoinAccept carrying a 16-octet CFList") {
    std::vector<uint8_t> frame = fromHex(kV11MessageHex);
    const std::vector<uint8_t> cfList = fromHex(
        "0102030405060708090a0b0c0d0e0f10");
    frame.insert(frame.end(), cfList.begin(), cfList.end());
    frame = withMic(frame, micFromHex("00000000"));
    CHECK_EQ(frame.size(), 38u);

    const JoinAcceptParseResult result = parseJoinAccept(frame);
    CHECK(result.ok());
    if (!result.ok()) return;
    CHECK_EQ(result.info.version, ProtocolVersion::V1_1);
    CHECK_EQ(result.info.cfList.size(), 16u);
    CHECK_HEX_EQ(std::vector<uint8_t>(result.info.cfList.data(),
                                      result.info.cfList.data() + 16),
                 "0102030405060708090a0b0c0d0e0f10");
}

TEST_CASE("parse legacy LoRaWAN 1.0.x JoinAccept with NetID layout") {
    // MHDR=0x20 | AppNonce(3)=aabbcc | NetID(3)=010203 |
    // DevAddr LE=0d0c0b0a | DLSettings=00 | RxDelay=02.
    std::vector<uint8_t> frame =
        fromHex("20aabbcc0102030d0c0b0a0002");
    frame = withMic(frame, micFromHex("aaaaaaaa"));
    CHECK_EQ(frame.size(), 17u);

    const JoinAcceptParseResult result = parseJoinAccept(frame);
    CHECK(result.ok());
    if (!result.ok()) return;
    const JoinAcceptInfo& info = result.info;
    CHECK_EQ(info.version, ProtocolVersion::V1_0_4);
    CHECK(!info.v11Layout);
    CHECK_HEX_EQ(std::vector<uint8_t>(info.nonce, info.nonce + 3), "aabbcc");
    CHECK_HEX_EQ(std::vector<uint8_t>(info.identity, info.identity + 3),
                 "010203");  // NetID lives in the first 3 identity bytes
    CHECK_EQ(info.devAddr, 0x0a0b0c0du);
    CHECK_EQ(info.rxDelay, 0x02u);
    CHECK_EQ(info.cfList.size(), 0u);

    // Legacy JoinAccept with CFList is 33 octets.
    std::vector<uint8_t> withCf = fromHex("20aabbcc0102030d0c0b0a0002");
    withCf.insert(withCf.end(), 16, static_cast<uint8_t>(0xEE));
    withCf = withMic(withCf, micFromHex("bbbbbbbb"));
    CHECK_EQ(withCf.size(), 33u);
    const JoinAcceptParseResult cfResult = parseJoinAccept(withCf);
    CHECK(cfResult.ok());
    if (cfResult.ok()) CHECK_EQ(cfResult.info.cfList.size(), 16u);
}

TEST_CASE("JoinAccept parser rejects malformed structures") {
    const std::vector<uint8_t> tooShort = fromHex("2001020304");
    CHECK_EQ(parseJoinAccept(tooShort).status,
             Status::TruncatedJoinAccept);
    CHECK_EQ(parseJoinAccept(nullptr, 0).status,
             Status::TruncatedJoinAccept);

    // JoinRequest MHDR is not a JoinAccept.
    std::vector<uint8_t> wrongType = fromHex(kV11MessageHex);
    wrongType[0] = 0x00;
    wrongType = withMic(wrongType, micFromHex("00000000"));
    CHECK_EQ(parseJoinAccept(wrongType).status, Status::BadMhdr);

    // CFList length that is neither 0 nor 16.
    std::vector<uint8_t> badCf = fromHex(kV11MessageHex);  // 18 message bytes
    badCf.insert(badCf.end(), 5, static_cast<uint8_t>(0x01));
    badCf = withMic(badCf, micFromHex("00000000"));  // total 27
    CHECK_EQ(parseJoinAccept(badCf).status,
             Status::BadJoinAcceptLayout);

    // Declaring the wrong generation for a well-formed frame fails.
    std::vector<uint8_t> v11 =
        withMic(fromHex(kV11MessageHex), micFromHex("00000000"));
    CHECK_EQ(parseJoinAcceptAs(v11, ProtocolVersion::V1_0_4).status,
             Status::BadJoinAcceptLayout);
}

TEST_CASE("DowngradeGuard blocks legacy JoinAccept under 1.1 policy") {
    DowngradeGuard guard;  // default policy: minimum = LoRaWAN 1.1
    CHECK_EQ(guard.policy().minimumVersion, ProtocolVersion::V1_1);

    CHECK(guard.evaluateOffer(ProtocolVersion::V1_1).accepted());
    CHECK_EQ(guard.establishedVersion(), ProtocolVersion::V1_1);

    // Every older generation is a blocked downgrade.
    CHECK(guard.evaluateOffer(ProtocolVersion::V1_0_4).blocked());
    CHECK(guard.evaluateOffer(ProtocolVersion::V1_0_3).blocked());
    CHECK(guard.evaluateOffer(ProtocolVersion::V1_0_2).blocked());
    CHECK_EQ(guard.establishedVersion(), ProtocolVersion::V1_1);

    CHECK(DowngradeGuard::isDowngrade(ProtocolVersion::V1_0_4,
                                      ProtocolVersion::V1_1));
    CHECK(!DowngradeGuard::isDowngrade(ProtocolVersion::V1_1,
                                       ProtocolVersion::V1_1));
    CHECK(!DowngradeGuard::isDowngrade(ProtocolVersion::V1_1,
                                       ProtocolVersion::V1_0_4));
}

TEST_CASE("DowngradeGuard blocks parsed legacy JoinAccept frames") {
    DowngradeGuard guard;
    std::vector<uint8_t> legacyFrame =
        withMic(fromHex("20aabbcc0102030d0c0b0a0002"),
                micFromHex("aaaaaaaa"));
    JoinAcceptParseResult parsed;
    const JoinEvaluation evaluation =
        negotiateJoinAccept(guard, legacyFrame, &parsed);
    CHECK(parsed.ok());
    CHECK_EQ(evaluation.decision, JoinDecision::DowngradeBlocked);
    CHECK(evaluation.blocked());
    CHECK(std::string(evaluation.reason).find("older") != std::string::npos);

    // The genuine 1.1 frame is accepted.
    std::vector<uint8_t> v11Frame =
        withMic(fromHex(kV11MessageHex), micFromHex("45056638"));
    const JoinEvaluation ok = negotiateJoinAccept(guard, v11Frame);
    CHECK(ok.accepted());
}

TEST_CASE("DowngradeGuard explicit interop mode accepts legacy without lowering") {
    JoinNegotiationPolicy policy;
    policy.minimumVersion = ProtocolVersion::V1_1;
    policy.allowDowngrade = true;
    DowngradeGuard guard(policy);

    const JoinEvaluation legacy = guard.evaluateOffer(ProtocolVersion::V1_0_4);
    CHECK(legacy.accepted());
    // The session floor must remain 1.1 even though a legacy accept was used.
    CHECK_EQ(guard.establishedVersion(), ProtocolVersion::V1_1);

    // Unknown versions are rejected even in interop mode.
    JoinEvaluation unknown;
    // ProtocolVersion has no invalid enumerator; simulate via a raw cast.
    unknown = guard.evaluateOffer(static_cast<ProtocolVersion>(99));
    CHECK_EQ(unknown.decision, JoinDecision::UnsupportedVersion);
}

TEST_CASE("downgrade is blocked even when legacy JoinAccept MIC is valid") {
    // A legacy 1.0 JoinAccept signed with the legacy AppKey MIC must still be
    // rejected by the version guard (fail-closed negotiation ordering).
    const Key128 appKey = keyFromHex("2b7e151628aed2a6abf7158809cf4f3c");
    std::vector<uint8_t> legacyMessage =
        fromHex("20aabbcc0102030d0c0b0a0002");
    const Mic4 mic = computeJoinMic(appKey, ByteView(legacyMessage));
    std::vector<uint8_t> legacyFrame = withMic(legacyMessage, mic);

    MacSecurityEngine engine;
    DowngradeGuard guard;
    const JoinEvaluation evaluation =
        engine.processJoinAccept(guard, legacyFrame, &appKey);
    CHECK_EQ(evaluation.decision, JoinDecision::DowngradeBlocked);
}

TEST_CASE("engine accepts authenticated 1.1 JoinAccept through guard") {
    const Key128 jsIntKey = keyFromHex("000102030405060708090a0b0c0d0e0f");
    std::vector<uint8_t> frame =
        withMic(fromHex(kV11MessageHex), micFromHex("45056638"));
    MacSecurityEngine engine;
    DowngradeGuard guard;

    const JoinEvaluation ok = engine.processJoinAccept(guard, frame, &jsIntKey);
    CHECK(ok.accepted());

    // Wrong JoinAccept key -> MIC failure, guard not consulted as accepted.
    const Key128 wrongKey = keyFromHex("00000000000000000000000000000001");
    DowngradeGuard guard2;
    const JoinEvaluation badMic =
        engine.processJoinAccept(guard2, frame, &wrongKey);
    CHECK_EQ(badMic.decision, JoinDecision::Malformed);
}

TEST_CASE("checkJoinAcceptNegotiation one-shot helper") {
    JoinNegotiationPolicy strict;
    const std::vector<uint8_t> legacy =
        withMic(fromHex("20aabbcc0102030d0c0b0a0002"),
                micFromHex("aaaaaaaa"));
    const JoinEvaluation blocked = checkJoinAcceptNegotiation(
        legacy.data(), legacy.size(), strict, ProtocolVersion::V1_1);
    CHECK_EQ(blocked.decision, JoinDecision::DowngradeBlocked);

    const std::vector<uint8_t> v11 =
        withMic(fromHex(kV11MessageHex), micFromHex("45056638"));
    const JoinEvaluation accepted = checkJoinAcceptNegotiation(
        v11.data(), v11.size(), strict, ProtocolVersion::V1_1);
    CHECK(accepted.accepted());

    CHECK(std::string(protocolVersionToString(ProtocolVersion::V1_1)) ==
          "LoRaWAN 1.1");
    CHECK(versionRank(ProtocolVersion::V1_0_2) <
          versionRank(ProtocolVersion::V1_1));
}
