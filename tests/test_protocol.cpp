#include <cstring>

#include "ldacs/ldacs.hpp"

#include "ldacs_test.hpp"

using namespace ldacs;
using ldacs::test::hexArray;

namespace {

struct Fixture {
    static constexpr uint32_t ICAO_A = 0x7C8A12u;
    static constexpr uint32_t ICAO_B = 0x3D2F9Bu;
    static constexpr uint16_t GS_A = 0x1101;
    static constexpr uint16_t GS_B = 0x2202;
    static constexpr uint16_t GS_ROGUE = 0x9999;
    static constexpr uint8_t CH_A = 7;
    static constexpr uint8_t CH_B = 12;

    Key32 rootA = hexArray<32>(
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
    Key32 rootB = hexArray<32>(
        "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210");
    Key32 rogueRoot = hexArray<32>(
        "1111111111111111111111111111111111111111111111111111111111111111");

    AircraftProfile profileA() const {
        AircraftProfile profile;
        profile.icaoAddress = ICAO_A;
        profile.makeRoot = rootA;
        profile.homeGsId = GS_A;
        profile.keyEpoch = 0;
        profile.authorizedGs = {GS_A, GS_B};
        profile.authorizedDataChannels = {CH_A, CH_B};
        return profile;
    }

    AircraftProfile profileB() const {
        AircraftProfile profile;
        profile.icaoAddress = ICAO_B;
        profile.makeRoot = rootB;
        profile.homeGsId = GS_A;
        profile.authorizedGs = {GS_A, GS_B};
        profile.authorizedDataChannels = {CH_A, CH_B};
        return profile;
    }

    LdacsAuthenticator gsA{Role::GroundStation, GS_A};
    LdacsAuthenticator gsB{Role::GroundStation, GS_B};
    LdacsAuthenticator ac{Role::Aircraft};
    LdacsAuthenticator acB{Role::Aircraft};

    Fixture() {
        AircraftProfile a = profileA();
        AircraftProfile b = profileB();
        gsA.addAircraft(a);
        gsB.addAircraft(a);
        ac.addAircraft(a);
        gsA.addAircraft(b);
        acB.addAircraft(b);
    }
};

FrameHeader header(FrameType type, Direction direction, uint16_t gsId,
                   uint8_t channelId, uint32_t superframe, uint16_t multiframe,
                   uint32_t icaoAddress = Fixture::ICAO_A) {
    FrameHeader h;
    h.type = type;
    h.direction = direction;
    h.icaoAddress = icaoAddress;
    h.gsId = gsId;
    h.channelId = channelId;
    h.superframe = superframe;
    h.multiframe = multiframe;
    return h;
}

Bytes asBytes(const char* text) {
    return Bytes(text, text + std::strlen(text));
}

HandoverCommand hoCommand(uint16_t targetGs, uint8_t targetCh, uint16_t sequence) {
    HandoverCommand command;
    command.reason = 1;
    command.targetGsId = targetGs;
    command.targetChannelId = targetCh;
    command.targetSuperframe = 200;
    command.hoSequence = sequence;
    return command;
}

} // namespace

LDACS_TEST(protocol_link_establishment_control_and_data) {
    Fixture f;

    // GS-A broadcasts an authenticated BCCH system-information frame.
    Bytes beacon = asBytes("LDACS-BCCH-SYSINFO");
    SealResult bcch = f.gsA.sealControl(
        header(FrameType::BCCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               100, 0),
        beacon);
    LDACS_CHECK(bcch.ok());
    VerifyOutcome beaconResult = f.ac.verify(bcch.frame);
    LDACS_CHECK(beaconResult.ok());
    LDACS_CHECK(beaconResult.frame.header.type == FrameType::BCCH);
    LDACS_CHECK(beaconResult.plaintext == beacon);

    // CCCH resource allocation (downlink common control).
    Bytes allocation = asBytes("CCCH-SLOT-ALLOC-42");
    SealResult ccch = f.gsA.sealControl(
        header(FrameType::CCCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               100, 1),
        allocation);
    LDACS_CHECK(ccch.ok());
    VerifyOutcome ccchResult = f.ac.verify(ccch.frame);
    LDACS_CHECK(ccchResult.ok());
    LDACS_CHECK(ccchResult.plaintext == allocation);

    // Aircraft sends an authenticated DCCH uplink resource request.
    Bytes request = asBytes("DCCH-UL-REQUEST");
    SealResult dcchUp = f.ac.sealControl(
        header(FrameType::DCCH, Direction::Uplink, Fixture::GS_A, Fixture::CH_A,
               100, 2),
        request);
    LDACS_CHECK(dcchUp.ok());
    VerifyOutcome upResult = f.gsA.verify(dcchUp.frame);
    LDACS_CHECK(upResult.ok());
    LDACS_CHECK(upResult.plaintext == request);

    // DCH user plane protected both directions with AES-128-GCM.
    Bytes downData = asBytes("DCH-DOWNLINK-PAYLOAD-0123456789");
    SealResult dchDown = f.gsA.sealData(
        header(FrameType::DCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               100, 3),
        downData);
    LDACS_CHECK(dchDown.ok());
    LDACS_CHECK(dchDown.frame.size() ==
                FRAME_HEADER_SIZE + downData.size() + GCM_TAG_SIZE);
    VerifyOutcome dchDownResult = f.ac.verify(dchDown.frame);
    LDACS_CHECK(dchDownResult.ok());
    LDACS_CHECK(dchDownResult.plaintext == downData);

    Bytes upData = asBytes("DCH-UPLINK-PAYLOAD-ABCDEF");
    SealResult dchUp = f.ac.sealData(
        header(FrameType::DCH, Direction::Uplink, Fixture::GS_A, Fixture::CH_A,
               100, 4),
        upData);
    LDACS_CHECK(dchUp.ok());
    VerifyOutcome dchUpResult = f.gsA.verify(dchUp.frame);
    LDACS_CHECK(dchUpResult.ok());
    LDACS_CHECK(dchUpResult.plaintext == upData);

    // Direction/channel-class key separation: derived keys must differ.
    const AircraftSession* acSession = f.ac.session(Fixture::ICAO_A);
    LDACS_CHECK(acSession->controlMacKey(Direction::Downlink, Fixture::GS_A,
                                        Fixture::CH_A) !=
                acSession->controlMacKey(Direction::Uplink, Fixture::GS_A,
                                        Fixture::CH_A));
    LDACS_CHECK(acSession->dataAesKey(Direction::Downlink, Fixture::GS_A,
                                     Fixture::CH_A) !=
                acSession->dataAesKey(Direction::Uplink, Fixture::GS_A,
                                     Fixture::CH_A));
    LDACS_CHECK(acSession->controlMacKey(Direction::Downlink, Fixture::GS_A,
                                        Fixture::CH_A) !=
                Key32{});
}

LDACS_TEST(protocol_handover_success_and_post_switch_traffic) {
    Fixture f;
    AircraftSession* acSession = f.ac.session(Fixture::ICAO_A);
    LDACS_CHECK(acSession->handover().state() == HoState::Attached);
    LDACS_CHECK(acSession->handover().servingGsId() == Fixture::GS_A);

    // Serving GS-A issues an authenticated BCCH handover command to GS-B.
    SealResult ho = f.gsA.sealHandoverCommand(
        header(FrameType::BCCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               101, 0),
        hoCommand(Fixture::GS_B, Fixture::CH_B, 1));
    LDACS_CHECK(ho.ok());
    VerifyOutcome hoResult = f.ac.verify(ho.frame);
    LDACS_CHECK(hoResult.ok());
    LDACS_CHECK(hoResult.handoverCommand);
    LDACS_CHECK(hoResult.handover.targetGsId == Fixture::GS_B);
    LDACS_CHECK(hoResult.handover.hoSequence == 1);

    LDACS_CHECK(acSession->handover().state() == HoState::Pending);
    LDACS_CHECK(acSession->handover().pendingTargetGsId() == Fixture::GS_B);
    LDACS_CHECK(acSession->handover().servingGsId() == Fixture::GS_A);

    // Wrong completion target is rejected and leaves Pending intact.
    LDACS_CHECK_EQ(f.ac.completeHandover(Fixture::ICAO_A, Fixture::GS_A,
                                        Fixture::CH_A),
                   AuthError::HoStateConflict);
    LDACS_CHECK(acSession->handover().state() == HoState::Pending);

    // Radio retuning completes the switch to GS-B / channel 12.
    LDACS_CHECK_EQ(f.ac.completeHandover(Fixture::ICAO_A, Fixture::GS_B,
                                         Fixture::CH_B),
                   AuthError::Ok);
    LDACS_CHECK(acSession->handover().state() == HoState::Attached);
    LDACS_CHECK(acSession->handover().servingGsId() == Fixture::GS_B);
    LDACS_CHECK(acSession->handover().completedHandovers() == 1u);

    // Post-handover downlink BCCH from GS-B verifies with GS-B context keys.
    SealResult bcchB = f.gsB.sealControl(
        header(FrameType::BCCH, Direction::Downlink, Fixture::GS_B, Fixture::CH_B,
               200, 0),
        asBytes("GS-B-BEACON-AFTER-HO"));
    VerifyOutcome bcchBResult = f.ac.verify(bcchB.frame);
    LDACS_CHECK(bcchBResult.ok());
    LDACS_CHECK(bcchBResult.plaintext == asBytes("GS-B-BEACON-AFTER-HO"));

    // Uplink DCCH to GS-B is accepted by the target ground station.
    SealResult dcchToB = f.ac.sealControl(
        header(FrameType::DCCH, Direction::Uplink, Fixture::GS_B, Fixture::CH_B,
               200, 1),
        asBytes("DCCH-TO-GS-B"));
    VerifyOutcome dcchBResult = f.gsB.verify(dcchToB.frame);
    LDACS_CHECK(dcchBResult.ok());

    // User plane over the new DCH slot works both directions.
    Bytes dlData = asBytes("DCH-OVER-GS-B-DOWNLINK");
    SealResult dchBdl = f.gsB.sealData(
        header(FrameType::DCH, Direction::Downlink, Fixture::GS_B, Fixture::CH_B,
               200, 2),
        dlData);
    VerifyOutcome dchBdlResult = f.ac.verify(dchBdl.frame);
    LDACS_CHECK(dchBdlResult.ok());
    LDACS_CHECK(dchBdlResult.plaintext == dlData);

    Bytes ulData = asBytes("DCH-OVER-GS-B-UPLINK");
    SealResult dchBul = f.ac.sealData(
        header(FrameType::DCH, Direction::Uplink, Fixture::GS_B, Fixture::CH_B,
               200, 3),
        ulData);
    VerifyOutcome dchBulResult = f.gsB.verify(dchBul.frame);
    LDACS_CHECK(dchBulResult.ok());
    LDACS_CHECK(dchBulResult.plaintext == ulData);

    // Keys are bound to GS-ID: GS-A and GS-B derived keys differ.
    LDACS_CHECK(acSession->controlMacKey(Direction::Downlink, Fixture::GS_A,
                                        Fixture::CH_A) !=
                acSession->controlMacKey(Direction::Downlink, Fixture::GS_B,
                                        Fixture::CH_B));
}

LDACS_TEST(protocol_handover_cancel_and_recommand_sequence) {
    Fixture f;
    AircraftSession* acSession = f.ac.session(Fixture::ICAO_A);

    SealResult ho1 = f.gsA.sealHandoverCommand(
        header(FrameType::BCCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               101, 0),
        hoCommand(Fixture::GS_B, Fixture::CH_B, 1));
    LDACS_CHECK(f.ac.verify(ho1.frame).ok());
    LDACS_CHECK(acSession->handover().state() == HoState::Pending);

    f.ac.cancelHandover(Fixture::ICAO_A);
    LDACS_CHECK(acSession->handover().state() == HoState::Attached);
    LDACS_CHECK(acSession->handover().servingGsId() == Fixture::GS_A);

    // Re-issuing the same HO sequence number is stale and rejected.
    SealResult hoStale = f.gsA.sealHandoverCommand(
        header(FrameType::BCCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               102, 0),
        hoCommand(Fixture::GS_B, Fixture::CH_B, 1));
    VerifyOutcome staleResult = f.ac.verify(hoStale.frame);
    LDACS_CHECK_ERROR(staleResult, HoSequenceStale);
    LDACS_CHECK(acSession->handover().state() == HoState::Attached);

    // A fresh monotonic sequence is accepted again.
    SealResult ho2 = f.gsA.sealHandoverCommand(
        header(FrameType::DCCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               103, 0),
        hoCommand(Fixture::GS_B, Fixture::CH_B, 2));
    VerifyOutcome ho2Result = f.ac.verify(ho2.frame);
    LDACS_CHECK(ho2Result.ok());
    LDACS_CHECK(acSession->handover().state() == HoState::Pending);
}

LDACS_TEST(attack_forged_bcch_with_bad_mac_is_blocked) {
    Fixture f;
    AircraftSession* acSession = f.ac.session(Fixture::ICAO_A);

    // Completely undecodable / random bytes.
    Bytes garbage = {0x00, 0x01, 0x02, 0xFF, 0xFE, 0x42};
    LDACS_CHECK_ERROR(f.ac.verify(garbage), MalformedFrame);

    // A structurally valid BCCH handover frame with a corrupted tag.
    SealResult forged = f.gsA.sealHandoverCommand(
        header(FrameType::BCCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               300, 0),
        hoCommand(Fixture::GS_B, Fixture::CH_B, 1));
    LDACS_CHECK(forged.ok());
    Bytes tamperedTag = forged.frame;
    tamperedTag.back() ^= 0x01;
    VerifyOutcome result = f.ac.verify(tamperedTag);
    LDACS_CHECK_ERROR(result, MacMismatch);

    // State must remain attached to the serving GS.
    LDACS_CHECK(acSession->handover().state() == HoState::Attached);
    LDACS_CHECK(acSession->handover().servingGsId() == Fixture::GS_A);
    LDACS_CHECK(acSession->handover().pendingTargetGsId() == 0);

    // Flipping a protected payload byte (target GS-ID) breaks the MAC.
    Bytes tamperedPayload = forged.frame;
    tamperedPayload[16 + 2] ^= 0xFF; // target GS-ID high byte
    LDACS_CHECK_ERROR(f.ac.verify(tamperedPayload), MacMismatch);
    LDACS_CHECK(acSession->handover().state() == HoState::Attached);
}

LDACS_TEST(attack_replayed_handover_and_counter_rollback_blocked) {
    Fixture f;
    AircraftSession* acSession = f.ac.session(Fixture::ICAO_A);

    SealResult ho = f.gsA.sealHandoverCommand(
        header(FrameType::BCCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               101, 0),
        hoCommand(Fixture::GS_B, Fixture::CH_B, 1));

    VerifyOutcome first = f.ac.verify(ho.frame);
    LDACS_CHECK(first.ok());
    LDACS_CHECK(acSession->handover().state() == HoState::Pending);

    // Exact replay of the signed BCCH is caught by the sliding window.
    LDACS_CHECK_ERROR(f.ac.verify(ho.frame), ReplayDetected);

    // Duplicate control frame in a normal context.
    SealResult ctrl = f.gsA.sealControl(
        header(FrameType::DCCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               200, 5),
        asBytes("counter-frame"));
    LDACS_CHECK(f.ac.verify(ctrl.frame).ok());
    LDACS_CHECK_ERROR(f.ac.verify(ctrl.frame), ReplayDetected);

    // Counter rollback far below the sliding-window floor with a freshly
    // signed (valid MAC) frame.
    SealResult rollback = f.gsA.sealControl(
        header(FrameType::DCCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               10, 4),
        asBytes("older-counter"));
    LDACS_CHECK_ERROR(f.ac.verify(rollback.frame), CounterRollback);

    // A counter far behind the window floor is also rollback.
    SealResult farOld = f.gsA.sealControl(
        header(FrameType::DCCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               1, 0),
        asBytes("very-old"));
    LDACS_CHECK_ERROR(f.ac.verify(farOld.frame), CounterRollback);

    // The rejected rollback must not have disturbed handover state.
    LDACS_CHECK(acSession->handover().state() == HoState::Pending);
    LDACS_CHECK(acSession->handover().pendingTargetGsId() == Fixture::GS_B);
}

LDACS_TEST(attack_rogue_ground_station_and_non_serving_bcch_blocked) {
    Fixture f;
    AircraftSession* acSession = f.ac.session(Fixture::ICAO_A);

    // Attacker uses its own MAKE root and spoofs the serving GS-ID. The MAC
    // cannot validate under the aircraft's provisioned key.
    LdacsAuthenticator rogue(Role::GroundStation);
    AircraftProfile rogueProfile = f.profileA();
    rogueProfile.makeRoot = f.rogueRoot;
    rogue.addAircraft(rogueProfile);

    SealResult spoofed = rogue.sealHandoverCommand(
        header(FrameType::BCCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               300, 0),
        hoCommand(Fixture::GS_B, Fixture::CH_B, 1));
    LDACS_CHECK(spoofed.ok());
    LDACS_CHECK_ERROR(f.ac.verify(spoofed.frame), MacMismatch);
    LDACS_CHECK(acSession->handover().state() == HoState::Attached);

    // A station that possesses valid session keys but is not in the aircraft
    // GS roster is rejected by policy before key use.
    LdacsAuthenticator insiderRogue(Role::GroundStation);
    insiderRogue.addAircraft(f.profileA());
    SealResult unrostered = insiderRogue.sealHandoverCommand(
        header(FrameType::BCCH, Direction::Downlink, Fixture::GS_ROGUE,
               Fixture::CH_A, 301, 0),
        hoCommand(Fixture::GS_B, Fixture::CH_B, 1));
    LDACS_CHECK(unrostered.ok());
    LDACS_CHECK_ERROR(f.ac.verify(unrostered.frame), GsNotAuthorized);

    // An authorized but non-serving neighbor GS cannot drive a handover:
    // only the serving GS may emit HO commands. This blocks a compromised
    // neighboring station from inducing a switch via authenticated BCCH.
    SealResult neighborHo = f.gsB.sealHandoverCommand(
        header(FrameType::BCCH, Direction::Downlink, Fixture::GS_B, Fixture::CH_B,
               302, 0),
        hoCommand(Fixture::GS_A, Fixture::CH_A, 1));
    LDACS_CHECK(neighborHo.ok());
    VerifyOutcome neighborResult = f.ac.verify(neighborHo.frame);
    LDACS_CHECK_ERROR(neighborResult, HoSenderNotServing);
    LDACS_CHECK(acSession->handover().state() == HoState::Attached);
    LDACS_CHECK(acSession->handover().servingGsId() == Fixture::GS_A);

    // HO targeting an unrostered GS from the serving GS is rejected.
    SealResult badTarget = f.gsA.sealHandoverCommand(
        header(FrameType::BCCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               303, 0),
        hoCommand(Fixture::GS_ROGUE, Fixture::CH_A, 1));
    LDACS_CHECK_ERROR(f.ac.verify(badTarget.frame), HoTargetUnauthorized);
    LDACS_CHECK(acSession->handover().state() == HoState::Attached);
}

LDACS_TEST(attack_cross_aircraft_key_mixing_blocked) {
    Fixture f;

    // Frame authentic for aircraft B, with its ICAO field rewritten to A.
    SealResult forB = f.gsA.sealControl(
        header(FrameType::DCCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               400, 0, Fixture::ICAO_B),
        asBytes("aircraft-B-frame"));
    LDACS_CHECK(forB.ok());

    Bytes rewrittenIcao = forB.frame;
    rewrittenIcao[2] = static_cast<uint8_t>(Fixture::ICAO_A >> 16);
    rewrittenIcao[3] = static_cast<uint8_t>(Fixture::ICAO_A >> 8);
    rewrittenIcao[4] = static_cast<uint8_t>(Fixture::ICAO_A & 0xFF);
    LDACS_CHECK_ERROR(f.ac.verify(rewrittenIcao), MacMismatch);

    // The aircraft-A host has no session for ICAO_B at all.
    LDACS_CHECK_ERROR(f.ac.verify(forB.frame), UnknownAircraft);

    // A frame carrying ICAO_A but tagged with aircraft B's root key fails.
    LdacsAuthenticator mixedKeySender(Role::GroundStation);
    AircraftProfile mixedProfile = f.profileA();
    mixedProfile.makeRoot = f.rootB;
    mixedKeySender.addAircraft(mixedProfile);
    SealResult keyMixed = mixedKeySender.sealControl(
        header(FrameType::BCCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               401, 0, Fixture::ICAO_A),
        asBytes("key-mix-attempt"));
    LDACS_CHECK(keyMixed.ok());
    LDACS_CHECK_ERROR(f.ac.verify(keyMixed.frame), MacMismatch);

    // Per-aircraft derived keys are cryptographically distinct.
    const AircraftSession* sessionA = f.gsA.session(Fixture::ICAO_A);
    const AircraftSession* sessionB = f.gsA.session(Fixture::ICAO_B);
    LDACS_CHECK(sessionA->controlMacKey(Direction::Downlink, Fixture::GS_A,
                                      Fixture::CH_A) !=
                sessionB->controlMacKey(Direction::Downlink, Fixture::GS_A,
                                        Fixture::CH_A));
    LDACS_CHECK(sessionA->dataAesKey(Direction::Uplink, Fixture::GS_A,
                                    Fixture::CH_A) !=
                sessionB->dataAesKey(Direction::Uplink, Fixture::GS_A,
                                      Fixture::CH_A));
}

LDACS_TEST(attack_dch_slot_tampering_and_channel_policy_blocked) {
    Fixture f;

    Bytes payload = asBytes("unauthorized-slot-tamper-test-payload");
    SealResult dch = f.gsA.sealData(
        header(FrameType::DCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               500, 0),
        payload);
    LDACS_CHECK(dch.ok());
    LDACS_CHECK(f.ac.verify(dch.frame).ok());

    // Ciphertext modification -> GCM tag mismatch.
    Bytes cipherTampered = dch.frame;
    cipherTampered[FRAME_HEADER_SIZE + 3] ^= 0x01;
    LDACS_CHECK_ERROR(f.ac.verify(cipherTampered), GcmAuthFailed);

    // Header/channel modification is covered by GCM AAD and key context.
    Bytes headerTampered = dch.frame;
    headerTampered[7] = Fixture::CH_B; // channel identifier byte
    LDACS_CHECK_ERROR(f.ac.verify(headerTampered), GcmAuthFailed);

    // Tag modification -> GCM tag mismatch.
    Bytes tagTampered = dch.frame;
    tagTampered.back() ^= 0xFF;
    LDACS_CHECK_ERROR(f.ac.verify(tagTampered), GcmAuthFailed);

    // Clearing the encryption/security bit is rejected by policy/structure.
    Bytes flagsTampered = dch.frame;
    flagsTampered[1] &= static_cast<uint8_t>(~SECCTL_ENC);
    LDACS_CHECK_ERROR(f.ac.verify(flagsTampered), MalformedFrame);

    // DCH on a channel not in the aircraft's assigned slot set.
    SealResult badChannel = f.gsA.sealData(
        header(FrameType::DCH, Direction::Downlink, Fixture::GS_A, 99, 501, 0),
        asBytes("on-unassigned-channel"));
    LDACS_CHECK(badChannel.ok());
    LDACS_CHECK_ERROR(f.ac.verify(badChannel.frame), ChannelNotAuthorized);
}

LDACS_TEST(protocol_direction_policy_and_unknown_aircraft) {
    Fixture f;

    // BCCH/CCCH must be downlink; an uplink broadcast/common frame is rejected.
    SealResult bcchUp = f.ac.sealControl(
        header(FrameType::BCCH, Direction::Uplink, Fixture::GS_A, Fixture::CH_A,
               600, 0),
        asBytes("bogus-uplink-bcch"));
    LDACS_CHECK(bcchUp.ok());
    LDACS_CHECK_ERROR(f.ac.verify(bcchUp.frame), DirectionTypeMismatch);

    SealResult ccchUp = f.ac.sealControl(
        header(FrameType::CCCH, Direction::Uplink, Fixture::GS_A, Fixture::CH_A,
               600, 1),
        asBytes("bogus-uplink-ccch"));
    LDACS_CHECK(ccchUp.ok());
    LDACS_CHECK_ERROR(f.ac.verify(ccchUp.frame), DirectionTypeMismatch);

    // Unknown ICAO address on the ground-station host.
    SealResult unknown = f.gsA.sealControl(
        header(FrameType::DCCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               601, 0, 0x123456u),
        asBytes("no-session"));
    // seal fails because gsA has no session for 0x123456.
    LDACS_CHECK(!unknown.ok());
    LDACS_CHECK_EQ(unknown.error, AuthError::UnknownAircraft);

    // Rewriting a known frame's ICAO to an unregistered address yields
    // UnknownAircraft at lookup time.
    SealResult known = f.gsA.sealControl(
        header(FrameType::DCCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               602, 0),
        asBytes("known-aircraft"));
    Bytes rewritten = known.frame;
    rewritten[2] = 0x12;
    rewritten[3] = 0x34;
    rewritten[4] = 0x56;
    LDACS_CHECK_ERROR(f.gsA.verify(rewritten), UnknownAircraft);
}

LDACS_TEST(protocol_verify_does_not_release_plaintext_on_failure) {
    Fixture f;
    SealResult dch = f.gsA.sealData(
        header(FrameType::DCH, Direction::Downlink, Fixture::GS_A, Fixture::CH_A,
               700, 0),
        asBytes("secret-plaintext-never-leaks"));

    Bytes tampered = dch.frame;
    tampered[16] ^= 0x01;
    VerifyOutcome result = f.ac.verify(tampered);
    LDACS_CHECK_ERROR(result, GcmAuthFailed);
    LDACS_CHECK(result.plaintext.empty());
}
