#include "test_framework.hpp"

#include <array>
#include <vector>

#include "gpon/security_engine.hpp"

using namespace gponsec;

namespace {

struct EnginePair {
    GponSecurityEngine olt;
    GponSecurityEngine onu;

    EnginePair()
        : olt(makeConfig(EngineRole::Olt, 7, 0x1234)),
          onu(makeConfig(EngineRole::Onu, 7, 0xABCD)) {
        for (GponSecurityEngine* engine : {&olt, &onu}) {
            engine->provisionPort(0x010, PortSecurity::Encrypted);
            engine->provisionPort(0x020, PortSecurity::Plain);
        }
        // Port 0x030 is enabled on the ONU via an Encrypted_Port_ID PLOAM;
        // the OLT provisions its own policy directly.
        olt.provisionPort(0x030, PortSecurity::Encrypted);
    }

    static EngineConfig makeConfig(EngineRole role, uint8_t onuId, uint64_t seed) {
        EngineConfig config;
        config.role = role;
        config.onuId = onuId;
        config.switchLeadFrames = 10;
        config.keyGenerator = deterministicKeyGenerator(seed);
        return config;
    }

    // Deliver a downstream PLOAM message (encoded on the wire) to the ONU.
    // Returns all reply messages produced across `copies` redundant sends.
    std::vector<ploam::Message> deliverDownstream(const ploam::Message& message,
                                                    unsigned copies = 1) {
        std::vector<ploam::Message> replies;
        for (unsigned copy = 0; copy < copies; ++copy) {
            const auto raw = ploam::encode(message);
            auto result = onu.handlePloamRaw(raw.data(), PloamDirection::Downstream);
            GPON_CHECK_TRUE(result.ok());
            if (result.ok()) {
                for (const auto& reply : result.value()) replies.push_back(reply);
            }
        }
        return replies;
    }

    // Deliver an upstream PLOAM message to the OLT; collects OLT replies.
    std::vector<ploam::Message> deliverUpstream(const ploam::Message& message,
                                                  unsigned copies = 1) {
        std::vector<ploam::Message> replies;
        for (unsigned copy = 0; copy < copies; ++copy) {
            const auto raw = ploam::encode(message);
            auto result = olt.handlePloamRaw(raw.data(), PloamDirection::Upstream);
            GPON_CHECK_TRUE(result.ok());
            if (result.ok()) {
                for (const auto& reply : result.value()) replies.push_back(reply);
            }
        }
        return replies;
    }

    void tickBoth(uint32_t sfc) {
        auto oltFrame = olt.beginGtcFrame(sfc);
        auto onuFrame = onu.beginGtcFrame(sfc);
        GPON_CHECK_TRUE(oltFrame.ok());
        GPON_CHECK_TRUE(onuFrame.ok());
    }
};

std::vector<uint8_t> patternPayload(size_t length, uint8_t seed = 0) {
    std::vector<uint8_t> payload(length);
    for (size_t i = 0; i < length; ++i) {
        payload[i] = static_cast<uint8_t>(seed + static_cast<int>(i) * 13 + 5);
    }
    return payload;
}

} // namespace

GPON_TEST(engine_end_to_end_key_switch_and_gem_sync) {
    EnginePair pair;

    // Start the SFC sequence at 1000 on both ends.
    pair.tickBoth(1000);

    // --- Key exchange #1 -----------------------------------------------------
    auto request = pair.olt.oltStartKeyExchange(1);
    GPON_CHECK_TRUE(request.ok());
    GPON_CHECK_EQ(request.value().type, ploam::TYPE_DOWNSTREAM_REQUEST_KEY);

    // Request_Key is sent three times; the ONU must generate ONE key and
    // re-emit the same two fragments for each copy.
    const std::vector<ploam::Message> fragments =
        pair.deliverDownstream(request.value(), ploam::KEY_REDUNDANCY_COPIES);
    GPON_CHECK_EQ(fragments.size(), 6u);

    // Feed all six fragment messages (two parts x three copies) to the OLT.
    for (const ploam::Message& fragment : fragments) {
        pair.deliverUpstream(fragment, 1);
    }
    GPON_CHECK_TRUE(pair.olt.keyManager().oltShadowReady());
    GPON_CHECK_EQ(pair.olt.keyManager().collector().copyCount(ploam::KEY_FRAGMENT_FIRST), 3u);
    GPON_CHECK_EQ(pair.olt.keyManager().collector().copyCount(ploam::KEY_FRAGMENT_SECOND), 3u);

    const Key128 key1 = pair.onu.keyManager().shadowSlot().keyBytes();
    GPON_CHECK_TRUE(
        constantTimeEqual(pair.olt.keyManager().shadowSlot().keyBytes(), key1));

    // OLT picks target SFC 1010 and sends Key_Switching_Time three times.
    auto switchTime = pair.olt.oltScheduleKeySwitch(1000, 1010);
    GPON_CHECK_TRUE(switchTime.ok());
    GPON_CHECK_EQ(switchTime.value().type, ploam::TYPE_DOWNSTREAM_KEY_SWITCHING_TIME);

    const std::vector<ploam::Message> acks =
        pair.deliverDownstream(switchTime.value(), ploam::KEY_REDUNDANCY_COPIES);
    GPON_CHECK_EQ(acks.size(), 3u); // one ACK per SwitchTime copy
    for (const ploam::Message& ack : acks) {
        pair.deliverUpstream(ack, 1);
    }
    GPON_CHECK_EQ(pair.olt.keyManager().acknowledgeCount(), 3u);
    GPON_CHECK_EQ(pair.onu.keyManager().phase(), KeyPhase::SwitchScheduled);
    GPON_CHECK_EQ(pair.onu.keyManager().switchTargetSfc(), 1010u);

    // Advance frames; activation happens exactly at SFC 1010 on both ends.
    for (uint32_t sfc = 1001; sfc <= 1009; ++sfc) {
        pair.tickBoth(sfc);
    }
    const auto oltAtTarget = pair.olt.beginGtcFrame(1010);
    const auto onuAtTarget = pair.onu.beginGtcFrame(1010);
    GPON_CHECK_TRUE(oltAtTarget.ok());
    GPON_CHECK_TRUE(onuAtTarget.ok());
    GPON_CHECK_TRUE(oltAtTarget.value().switched);
    GPON_CHECK_TRUE(onuAtTarget.value().switched);
    GPON_CHECK_TRUE(pair.olt.keyManager().hasActiveKey());
    GPON_CHECK_TRUE(pair.onu.keyManager().hasActiveKey());
    GPON_CHECK_TRUE(constantTimeEqual(pair.olt.keyManager().activeSlot().keyBytes(), key1));
    GPON_CHECK_TRUE(constantTimeEqual(pair.onu.keyManager().activeSlot().keyBytes(), key1));

    // --- Encrypted GEM traffic at SFC 1012 ----------------------------------
    const GemCounterContext context = makeGemContext(1012, 200); // IFC = 50
    const std::vector<uint8_t> plaintext = patternPayload(100, 0x01);

    auto encrypted = pair.olt.encryptGemPayload(0x010, plaintext, context);
    GPON_CHECK_TRUE(encrypted.ok());
    const std::vector<uint8_t> ciphertext = encrypted.take();
    GPON_CHECK_EQ(ciphertext.size(), plaintext.size());
    GPON_CHECK_FALSE(std::equal(ciphertext.begin(), ciphertext.end(), plaintext.begin()));

    auto decrypted = pair.onu.decryptGemPayload(0x010, ciphertext, context);
    GPON_CHECK_TRUE(decrypted.ok());
    GPON_CHECK_TRUE(std::equal(decrypted.value().begin(), decrypted.value().end(),
                               plaintext.begin()));

    // Counter synchronization: a wrong SFC/IFC context desynchronizes.
    auto wrongContext = pair.onu.decryptGemPayload(0x010, ciphertext,
                                                    makeGemContext(1013, 200));
    GPON_CHECK_TRUE(wrongContext.ok());
    GPON_CHECK_FALSE(std::equal(wrongContext.value().begin(), wrongContext.value().end(),
                                plaintext.begin()));

    // Plain port passes through untouched on both directions.
    const std::vector<uint8_t> plainPayload = patternPayload(48, 0x77);
    auto plainTx = pair.olt.encryptGemPayload(0x020, plainPayload, context);
    GPON_CHECK_TRUE(plainTx.ok());
    GPON_CHECK_TRUE(std::equal(plainTx.value().begin(), plainTx.value().end(),
                               plainPayload.begin()));
    auto plainRx = pair.onu.decryptGemPayload(0x020, plainTx.value(), context);
    GPON_CHECK_TRUE(std::equal(plainRx.value().begin(), plainRx.value().end(),
                               plainPayload.begin()));

    // Port enabled through Encrypted_Port_ID PLOAM works after provisioning.
    const ploam::Message portConfig =
        ploam::buildEncryptedPortId(7, {{0x030, true}});
    const auto portReply = pair.deliverDownstream(portConfig, 1);
    GPON_CHECK_TRUE(portReply.empty());
    GPON_CHECK_EQ(pair.onu.portPolicy().securityOf(0x030), PortSecurity::Encrypted);
    auto port30Ct = pair.olt.encryptGemPayload(0x030, plaintext, context);
    GPON_CHECK_TRUE(port30Ct.ok());
    auto port30Pt = pair.onu.decryptGemPayload(0x030, port30Ct.value(), context);
    GPON_CHECK_TRUE(std::equal(port30Pt.value().begin(), port30Pt.value().end(),
                               plaintext.begin()));

    // --- Attack: unauthorized port injection --------------------------------
    auto injected = pair.olt.encryptGemPayload(0x999, plaintext, context);
    GPON_CHECK_FALSE(injected.ok());
    GPON_CHECK_EQ(injected.error(), GponError::UnauthorizedPort);
    auto injectedRx = pair.onu.decryptGemPayload(0x999, ciphertext, context);
    GPON_CHECK_EQ(injectedRx.error(), GponError::UnauthorizedPort);

    // --- Attack: replayed / stale superframe counters -----------------------
    auto replay = pair.olt.beginGtcFrame(1010);
    GPON_CHECK_FALSE(replay.ok());
    GPON_CHECK_EQ(replay.error(), GponError::ReplayDetected);
    auto stale = pair.onu.beginGtcFrame(1009);
    GPON_CHECK_FALSE(stale.ok());
    GPON_CHECK_EQ(stale.error(), GponError::CounterStale);

    // --- Attack: corrupted PLOAM CRC is rejected ----------------------------
    auto badRaw = ploam::encode(request.value());
    badRaw[3] ^= 0xFF;
    auto crcResult = pair.onu.handlePloamRaw(badRaw.data(), PloamDirection::Downstream);
    GPON_CHECK_FALSE(crcResult.ok());
    GPON_CHECK_EQ(crcResult.error(), GponError::CrcMismatch);

    // --- Addressing: PLOAM for another ONU is ignored ----------------------
    GponSecurityEngine otherOnu(EnginePair::makeConfig(EngineRole::Onu, 8, 0x9999));
    auto foreignSwitch = otherOnu.handlePloam(switchTime.value(),
                                              PloamDirection::Downstream);
    GPON_CHECK_TRUE(foreignSwitch.ok());
    GPON_CHECK_TRUE(foreignSwitch.value().empty());
    GPON_CHECK_EQ(otherOnu.keyManager().phase(), KeyPhase::NoKey);

    // Role/direction mismatch is rejected.
    auto wrongDirection = pair.olt.handlePloam(request.value(),
                                                PloamDirection::Downstream);
    GPON_CHECK_FALSE(wrongDirection.ok());
    GPON_CHECK_EQ(wrongDirection.error(), GponError::WrongDirection);

    // --- Key exchange #2: switch to K2 and zeroize K1 ------------------------
    for (uint32_t sfc = 1011; sfc <= 1020; ++sfc) pair.tickBoth(sfc);

    auto request2 = pair.olt.oltStartKeyExchange(2);
    GPON_CHECK_TRUE(request2.ok());
    const auto fragments2 = pair.deliverDownstream(request2.value(), 1);
    GPON_CHECK_EQ(fragments2.size(), 2u);
    for (const auto& fragment : fragments2) pair.deliverUpstream(fragment, 3);
    GPON_CHECK_TRUE(pair.olt.keyManager().oltShadowReady());

    const Key128 key2 = pair.onu.keyManager().shadowSlot().keyBytes();
    GPON_CHECK_FALSE(constantTimeEqual(key1, key2));

    auto switch2 = pair.olt.oltScheduleKeySwitch(1020, 1030);
    GPON_CHECK_TRUE(switch2.ok());
    pair.deliverDownstream(switch2.value(), 1);

    for (uint32_t sfc = 1021; sfc <= 1030; ++sfc) pair.tickBoth(sfc);
    GPON_CHECK_TRUE(pair.olt.keyManager().activeSlot().valid());
    GPON_CHECK_TRUE(pair.onu.keyManager().activeSlot().valid());
    GPON_CHECK_TRUE(constantTimeEqual(pair.olt.keyManager().activeSlot().keyBytes(), key2));
    GPON_CHECK_TRUE(constantTimeEqual(pair.onu.keyManager().activeSlot().keyBytes(), key2));
    GPON_CHECK_EQ(pair.onu.keyManager().activationCount(), 2u);
    // First switch wiped one shadow copy; second switch wipes expired K1
    // active slot and the K2 shadow residual.
    GPON_CHECK_EQ(pair.onu.zeroizationCount(), 3u);

    const GemCounterContext context2 = makeGemContext(1031, 12);
    const std::vector<uint8_t> traffic = patternPayload(200, 0x55);
    auto ct2 = pair.olt.encryptGemPayload(0x010, traffic, context2);
    GPON_CHECK_TRUE(ct2.ok());
    auto pt2 = pair.onu.decryptGemPayload(0x010, ct2.value(), context2);
    GPON_CHECK_TRUE(pt2.ok());
    GPON_CHECK_TRUE(std::equal(pt2.value().begin(), pt2.value().end(), traffic.begin()));

    // K2 keystream differs from K1 at the same counter context.
    GemPayloadCipher cipherK1(key1, 1);
    const std::vector<uint8_t> k1Stream = cipherK1.crypt(traffic, context2);
    GPON_CHECK_FALSE(std::equal(k1Stream.begin(), k1Stream.end(), ct2.value().begin()));
}

GPON_TEST(engine_sfc_wrap_is_accepted_and_replay_blocked) {
    EngineConfig config;
    config.role = EngineRole::Onu;
    config.onuId = 1;
    GponSecurityEngine engine(config);

    GPON_CHECK_TRUE(engine.beginGtcFrame(GPON_SFC_MOD - 2).ok());
    GPON_CHECK_TRUE(engine.beginGtcFrame(GPON_SFC_MOD - 1).ok());
    const auto wrapFrame = engine.beginGtcFrame(0);
    GPON_CHECK_TRUE(wrapFrame.ok());
    GPON_CHECK_EQ(engine.superframeMonitor().wrapEpoch(), 1u);
    GPON_CHECK_TRUE(engine.beginGtcFrame(1).ok());

    const auto replay = engine.beginGtcFrame(1);
    GPON_CHECK_FALSE(replay.ok());
    GPON_CHECK_EQ(replay.error(), GponError::ReplayDetected);

    // A backward jump to an older counter that is not a legal wrap is rejected.
    const auto rollback = engine.beginGtcFrame(0);
    GPON_CHECK_FALSE(rollback.ok());
    GPON_CHECK_EQ(rollback.error(), GponError::CounterStale);
}

GPON_TEST(engine_encrypted_port_without_key_is_refused) {
    EngineConfig config;
    config.role = EngineRole::Onu;
    GponSecurityEngine engine(config);
    engine.provisionPort(0x010, PortSecurity::Encrypted);

    const std::vector<uint8_t> payload(32, 0xAA);
    const GemCounterContext context{0, 0};
    auto result = engine.decryptGemPayload(0x010, payload, context);
    GPON_CHECK_FALSE(result.ok());
    GPON_CHECK_EQ(result.error(), GponError::NoActiveKey);

    // A plain provisioned port still passes before any key exchange.
    engine.provisionPort(0x020, PortSecurity::Plain);
    auto plain = engine.decryptGemPayload(0x020, payload, context);
    GPON_CHECK_TRUE(plain.ok());
    GPON_CHECK_TRUE(std::equal(plain.value().begin(), plain.value().end(), payload.begin()));
}
