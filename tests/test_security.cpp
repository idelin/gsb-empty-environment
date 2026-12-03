#include "test_helpers.hpp"

using namespace lorawan11;
using namespace ltest;

namespace {

constexpr uint32_t kDevAddr = 0x01020304u;

// Build and dual-sign a LoRaWAN 1.1 unconfirmed uplink frame. The 16-bit
// FCnt carried in FHDR equals the full counter for the small test sequence.
std::vector<uint8_t> makeDualUplink(const SessionKeys11& keys, uint16_t fcnt,
                                    uint8_t txDr = 5, uint8_t txCh = 2,
                                    uint16_t confFcnt = 0,
                                    const std::vector<uint8_t>& tail =
                                        fromHex("0148656c6c6f")) {
    const uint8_t fctrl = makeFCtrl(false, false, false, false, 0);
    std::vector<uint8_t> message = buildDataMessage(
        MType::UnconfirmedDataUp, kDevAddr, fctrl, fcnt, {}, tail);
    UplinkMicParams params;
    params.confFcnt = confFcnt;
    params.txDr = txDr;
    params.txCh = txCh;
    params.direction = Direction::Uplink;
    params.devAddr = kDevAddr;
    params.fcntUp = static_cast<uint32_t>(fcnt);
    const Mic4 mic = computeUplinkDualMic(keys.fNwkSIntKey,
                                           keys.sNwkSIntKey, params,
                                           ByteView(message));
    return withMic(std::move(message), mic);
}

UplinkOptions matchingOptions(uint8_t txDr = 5, uint8_t txCh = 2,
                              uint16_t confFcnt = 0) {
    UplinkOptions options;
    options.txDr = txDr;
    options.txCh = txCh;
    options.confFcnt = confFcnt;
    options.checkReplay = true;
    return options;
}

SessionKeys11 testKeys() {
    const Key128 nwk = keyFromHex("000102030405060708090a0b0c0d0e0f");
    const Key128 app = keyFromHex("ffeeddccbbaa99887766554433221100");
    const Eui64 joinEui = euiFromHex("1122334455667788");
    return deriveSessionKeys11(nwk, app, 0x123456u, joinEui, 0x0102);
}

}  // namespace

TEST_CASE("engine accepts a correctly dual-signed 1.1 uplink") {
    MacSecurityEngine engine(32);
    const SessionKeys11 keys = testKeys();
    engine.setSessionKeys11(keys);

    const std::vector<uint8_t> frame = makeDualUplink(keys, 0);
    const SecurityReport report =
        engine.verifyUplink(frame, matchingOptions());
    CHECK(report.ok());
    if (!report.ok()) {
        std::printf("    reason: %s\n", report.reason);
        return;
    }
    CHECK(report.frameParsed);
    CHECK_EQ(report.fcnt32, 0u);
    CHECK(report.forwardingMicValid);
    CHECK(report.serviceMicValid);
    CHECK(report.counterAccepted);
    CHECK_EQ(report.fcntDecision.verdict, FCntVerdict::AcceptedNewHigh);
    CHECK_EQ(engine.uplinkWindow().highWater(), 0u);
}

TEST_CASE("engine rejects replayed and stale frames after valid MIC") {
    MacSecurityEngine engine(32);
    const SessionKeys11 keys = testKeys();
    engine.setSessionKeys11(keys);
    const UplinkOptions opts = matchingOptions();

    for (uint16_t fcnt = 0; fcnt <= 2; ++fcnt) {
        const std::vector<uint8_t> frame = makeDualUplink(keys, fcnt);
        const SecurityReport report = engine.verifyUplink(frame, opts);
        CHECK(report.ok());
        if (!report.ok()) std::printf("    fcnt %u reason: %s\n", fcnt,
                                      report.reason);
    }

    // Exact retransmission of FCnt=1 passes MIC but is filtered as replay.
    const std::vector<uint8_t> retry = makeDualUplink(keys, 1);
    const SecurityReport replay = engine.verifyUplink(retry, opts);
    CHECK_EQ(replay.status, Status::ReplayDetected);
    CHECK(replay.forwardingMicValid);
    CHECK(replay.serviceMicValid);
    CHECK_EQ(replay.fcntDecision.verdict, FCntVerdict::DuplicateReplay);

    // A large forward jump clears the window bitmap.
    const std::vector<uint8_t> jump = makeDualUplink(keys, 100);
    CHECK(engine.verifyUplink(jump, opts).ok());

    // FCnt=50 is now older than the 32-wide window floor (100-50 >= 32).
    const std::vector<uint8_t> stale = makeDualUplink(keys, 50);
    const SecurityReport staleReport = engine.verifyUplink(stale, opts);
    CHECK_EQ(staleReport.status, Status::StaleFrameCounter);
    CHECK(staleReport.forwardingMicValid);
}

TEST_CASE("engine fails closed on MIC tampering without touching counters") {
    MacSecurityEngine engine(32);
    const SessionKeys11 keys = testKeys();
    engine.setSessionKeys11(keys);
    const UplinkOptions opts = matchingOptions();

    // Tamper the forwarding half.
    std::vector<uint8_t> badF = makeDualUplink(keys, 7);
    badF[badF.size() - 2] ^= 0xFF;  // MIC byte [2] = forwarding half first
    const SecurityReport rF = engine.verifyUplink(badF, opts);
    CHECK_EQ(rF.status, Status::ForwardingMicMismatch);
    CHECK(!rF.forwardingMicValid);
    CHECK(!engine.uplinkWindow().initialized());  // no state poisoning

    // Tamper the service half only.
    std::vector<uint8_t> badS = makeDualUplink(keys, 7);
    badS[badS.size() - 4] ^= 0x01;  // MIC byte [0] = service half first
    const SecurityReport rS = engine.verifyUplink(badS, opts);
    CHECK_EQ(rS.status, Status::ServiceMicMismatch);
    CHECK(rS.forwardingMicValid);
    CHECK(!rS.serviceMicValid);
    CHECK(!engine.uplinkWindow().initialized());

    // The genuine frame for FCnt=7 is then accepted.
    const std::vector<uint8_t> good = makeDualUplink(keys, 7);
    CHECK(engine.verifyUplink(good, opts).ok());
    CHECK_EQ(engine.uplinkWindow().highWater(), 7u);
}

TEST_CASE("ForwardingOnly mode acts as the fNS verify-and-forward gate") {
    MacSecurityEngine engine(32);
    const SessionKeys11 keys = testKeys();
    engine.setSessionKeys11(keys);
    engine.setMicMode(MicMode::ForwardingOnly);

    const std::vector<uint8_t> frame = makeDualUplink(keys, 3);
    UplinkOptions opts = matchingOptions();
    const SecurityReport report = engine.verifyUplink(frame, opts);
    CHECK(report.ok());
    CHECK(report.forwardingMicValid);
    CHECK(!report.serviceMicValid);  // service stage not evaluated here

    // A frame whose forwarding half is bad is dropped at the edge.
    std::vector<uint8_t> bad = frame;
    bad[bad.size() - 2] ^= 0x0F;
    const SecurityReport badReport = engine.verifyUplink(bad, opts);
    CHECK_EQ(badReport.status, Status::ForwardingMicMismatch);
}

TEST_CASE("legacy 1.0 single-MIC uplink path and replay") {
    MacSecurityEngine engine(32);
    const Key128 appKey = keyFromHex("2b7e151628aed2a6abf7158809cf4f3c");
    const uint8_t netId[3] = {0x00, 0x00, 0x01};
    const SessionKeys10 legacy = deriveSessionKeys10(appKey, 0x010203u, netId,
                                                     0x0001);
    engine.setProtocol(ProtocolVersion::V1_0_4);  // switches to LegacySingle
    engine.setLegacyNetworkKey(legacy.nwkSKey);
    CHECK_EQ(engine.micMode(), MicMode::LegacySingle);

    auto buildLegacy = [&](uint16_t fcnt, const Key128& key) {
        std::vector<uint8_t> message = buildDataMessage(
            MType::UnconfirmedDataUp, kDevAddr, 0x00, fcnt, {},
            fromHex("016869"));
        const Mic4 mic = computeDataMicB0(key, Direction::Uplink, kDevAddr,
                                         fcnt, ByteView(message));
        return withMic(std::move(message), mic);
    };

    const std::vector<uint8_t> frame = buildLegacy(0, legacy.nwkSKey);
    const SecurityReport report = engine.verifyUplink(frame);
    CHECK(report.ok());
    CHECK(report.legacyMicValid);

    const SecurityReport retry = engine.verifyUplink(frame);
    CHECK_EQ(retry.status, Status::ReplayDetected);

    // MIC produced with the wrong key is rejected before replay handling.
    const std::vector<uint8_t> wrongKeyFrame =
        buildLegacy(1, legacy.appSKey);
    const SecurityReport wrong = engine.verifyUplink(wrongKeyFrame);
    CHECK_EQ(wrong.status, Status::MicMismatch);
}

TEST_CASE("downlink uses SNwkSIntKey MIC and an independent counter window") {
    MacSecurityEngine engine(32);
    const SessionKeys11 keys = testKeys();
    engine.setSessionKeys11(keys);

    auto buildDownlink = [&](uint16_t fcnt) {
        const uint8_t fctrl = makeFCtrl(true, true, false, true, 0);
        std::vector<uint8_t> message = buildDataMessage(
            MType::ConfirmedDataDown, kDevAddr, fctrl, fcnt, {},
            fromHex("0100"));
        const Mic4 mic = computeDataMicB0(keys.sNwkSIntKey,
                                          Direction::Downlink, kDevAddr, fcnt,
                                          ByteView(message));
        return withMic(std::move(message), mic);
    };

    const std::vector<uint8_t> down0 = buildDownlink(0);
    const SecurityReport r0 = engine.verifyDownlink(down0);
    CHECK(r0.ok());
    CHECK(r0.legacyMicValid);  // full 4-byte B0 MIC verified with service key
    CHECK_EQ(engine.downlinkWindow().highWater(), 0u);

    const SecurityReport replay = engine.verifyDownlink(down0);
    CHECK_EQ(replay.status, Status::ReplayDetected);

    // Uplink and downlink FCnt streams are independent.
    const std::vector<uint8_t> up0 = makeDualUplink(keys, 0);
    const SecurityReport upReport =
        engine.verifyUplink(up0, matchingOptions());
    CHECK(upReport.ok());
    CHECK_EQ(engine.uplinkWindow().highWater(), 0u);
    CHECK_EQ(engine.downlinkWindow().highWater(), 0u);

    // A downlink MIC signed with the forwarding key is rejected.
    std::vector<uint8_t> badDown = buildDownlink(1);
    // Re-sign correctly then corrupt is unnecessary: build with wrong key.
    {
        const uint8_t fctrl = makeFCtrl(true, false, false, false, 0);
        std::vector<uint8_t> message = buildDataMessage(
            MType::UnconfirmedDataDown, kDevAddr, fctrl, 1, {}, {});
        const Mic4 mic = computeDataMicB0(keys.fNwkSIntKey,
                                          Direction::Downlink, kDevAddr, 1,
                                          ByteView(message));
        badDown = withMic(std::move(message), mic);
    }
    const SecurityReport bad = engine.verifyDownlink(badDown);
    CHECK_EQ(bad.status, Status::MicMismatch);
}

TEST_CASE("engine reports parse failures without state changes") {
    MacSecurityEngine engine;
    const std::vector<uint8_t> garbage = fromHex("ffffffffffff");
    const SecurityReport report = engine.verifyUplink(garbage);
    CHECK(!report.ok());
    CHECK(!report.frameParsed);
    CHECK_EQ(report.status, Status::FrameTooShort);
    CHECK(!engine.uplinkWindow().initialized());

    const SecurityReport noKeys = engine.verifyUplink(
        makeDualUplink(testKeys(), 0), matchingOptions());
    // A fresh engine without keys configured cannot verify the dual MIC.
    CHECK_EQ(noKeys.status, Status::InvalidArgument);
}

TEST_CASE("full OTAA 1.1 join then dual-MIC uplink integration") {
    const Key128 nwkKey = keyFromHex("000102030405060708090a0b0c0d0e0f");
    const Key128 appKey = keyFromHex("ffeeddccbbaa99887766554433221100");
    const Eui64 joinEui = euiFromHex("1122334455667788");
    const uint32_t joinNonce = 0x123456u;
    const uint16_t devNonce = 0x0102;
    const SessionKeys11 keys =
        deriveSessionKeys11(nwkKey, appKey, joinNonce, joinEui, devNonce);

    // Construct the 1.1 JoinAccept message using the same negotiation values
    // and authenticate it with JSIntKey.
    std::vector<uint8_t> joinAcceptMessage;
    joinAcceptMessage.push_back(0x20);  // MType=JoinAccept, Major=0
    appendLe32(joinAcceptMessage, joinNonce);
    // JoinNonce is only 3 bytes: appendLe32 wrote 4 (low 3 + one zero high);
    // rebuild precisely: drop the 4th byte to keep the 3-octet nonce field.
    joinAcceptMessage.pop_back();
    joinAcceptMessage.insert(joinAcceptMessage.end(), joinEui.begin(),
                              joinEui.end());
    appendLe32(joinAcceptMessage, kDevAddr);
    joinAcceptMessage.push_back(0x00);  // DLSettings
    joinAcceptMessage.push_back(0x01);  // RxDelay
    CHECK_EQ(joinAcceptMessage.size(), 18u);
    const Mic4 joinMic = computeJoinMic(keys.jsIntKey,
                                        ByteView(joinAcceptMessage));
    const std::vector<uint8_t> joinAcceptFrame =
        withMic(joinAcceptMessage, joinMic);
    CHECK_EQ(joinAcceptFrame.size(), 22u);

    MacSecurityEngine engine(32);
    DowngradeGuard guard;  // strict LoRaWAN 1.1 floor
    const JoinEvaluation joinResult =
        engine.processJoinAccept(guard, joinAcceptFrame, &keys.jsIntKey);
    CHECK(joinResult.accepted());

    // The derived session keys protect the first uplink data frame.
    engine.setSessionKeys11(keys);
    engine.resetCounters(0, 0);
    const std::vector<uint8_t> uplink = makeDualUplink(keys, 0);
    const SecurityReport uplinkReport =
        engine.verifyUplink(uplink, matchingOptions());
    CHECK(uplinkReport.ok());
    CHECK(uplinkReport.forwardingMicValid);
    CHECK(uplinkReport.serviceMicValid);
}
