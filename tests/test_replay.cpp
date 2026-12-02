// Scenario 2: per-(SessionID, SerialNumber) 48-bit monotonic replay window,
// clock-drift tolerance, exact replay blocking, 0xFFFFFFFFFFFF saturation and
// wrap blocking, and composite-key isolation across sessions/devices.

#include "knx_firewall/knx_firewall.hpp"
#include "support/frame_builder.hpp"
#include "support/test_framework.hpp"

#include <array>
#include <cstdint>
#include <vector>

using namespace knxtest;
using knxfw::Byte;

namespace {

knxfw::ByteVector frameFor(std::uint64_t sequence,
                           std::uint16_t sessionId = 0x0001,
                           const std::array<Byte, 6>& serial =
                               kLightingGatewaySerial) {
    return buildSecuredCemi(CemiSpec{}, sequence, sessionId, serial,
                             static_cast<std::uint16_t>(sequence & 0xFFFFu),
                             kTestSessionKey);
}

}  // namespace

KNX_TEST(SCENARIO_2_replay_and_saturation_blocked) {
    // --- End-to-end replay + drift window through the firewall -------------
    knxfw::KnxFirewall firewall(makeCcmCallback(kTestSessionKey), 8);

    const knxfw::ByteVector frame1 = frameFor(1);
    const knxfw::ByteVector frame2 = frameFor(2);
    const knxfw::ByteVector frame10 = frameFor(10);
    const knxfw::ByteVector frame9 = frameFor(9);
    const knxfw::ByteVector frame4 = frameFor(4);
    const knxfw::ByteVector frame3 = frameFor(3);

    CHECK(firewall.inspect(knxfw::ByteView(frame1)).ok());
    CHECK(firewall.inspect(knxfw::ByteView(frame2)).ok());

    // Exact byte replay of frame 1 must be blocked.
    knxfw::InspectionReport replay1 =
        firewall.inspect(knxfw::ByteView(frame1));
    CHECK_EQ(replay1.error, knxfw::ErrorCode::ReplayDetected);

    // Forward jump advances the high-water mark.
    CHECK(firewall.inspect(knxfw::ByteView(frame10)).ok());

    // Slightly out-of-order frame inside the drift window is tolerated.
    CHECK(firewall.inspect(knxfw::ByteView(frame9)).ok());

    // Replay of the just-accepted out-of-order frame is blocked.
    knxfw::InspectionReport replay9 =
        firewall.inspect(knxfw::ByteView(frame9));
    CHECK_EQ(replay9.error, knxfw::ErrorCode::ReplayDetected);

    // Other unseen sequences inside the window are accepted (drift tolerance).
    CHECK(firewall.inspect(knxfw::ByteView(frame4)).ok());
    CHECK(firewall.inspect(knxfw::ByteView(frame3)).ok());

    // frame2 was pruned from the bounded window and is far below the floor:
    // it is treated as a stale replay.
    knxfw::InspectionReport stale2 =
        firewall.inspect(knxfw::ByteView(frame2));
    CHECK_EQ(stale2.error, knxfw::ErrorCode::ReplayDetected);

    // --- Saturation and wrap ------------------------------------------------
    knxfw::KnxFirewall saturatedFirewall(makeCcmCallback(kTestSessionKey), 16);

    const knxfw::ByteVector frameMaxMinusOne =
        frameFor(knxfw::kSequenceIdentifierMax - 1);
    const knxfw::ByteVector frameMax =
        frameFor(knxfw::kSequenceIdentifierMax);
    const knxfw::ByteVector frameZero = frameFor(0);

    CHECK(saturatedFirewall.inspect(knxfw::ByteView(frameMaxMinusOne)).ok());

    knxfw::InspectionReport saturated =
        saturatedFirewall.inspect(knxfw::ByteView(frameMax));
    CHECK_EQ(saturated.error, knxfw::ErrorCode::SequenceSaturated);

    // A wrap to zero after the counter ran to the top is blocked.
    knxfw::InspectionReport wrapped =
        saturatedFirewall.inspect(knxfw::ByteView(frameZero));
    CHECK(wrapped.error == knxfw::ErrorCode::SequenceWrapDetected ||
          wrapped.error == knxfw::ErrorCode::ReplayDetected);

    // --- Composite-key isolation / cross-session reuse ----------------------
    knxfw::KnxFirewall crossFirewall(makeCcmCallback(kTestSessionKey), 16);

    const knxfw::ByteVector sess1Seq100 = frameFor(100, 0x0001);
    const knxfw::ByteVector sess2Seq100 = frameFor(100, 0x0002);
    const knxfw::ByteVector otherSerialSeq100 =
        frameFor(100, 0x0001, kFireControllerSerial);

    CHECK(crossFirewall.inspect(knxfw::ByteView(sess1Seq100)).ok());
    // Same sequence value in a different session is an independent window.
    CHECK(crossFirewall.inspect(knxfw::ByteView(sess2Seq100)).ok());
    // Same session, different device serial is also isolated.
    CHECK(crossFirewall.inspect(knxfw::ByteView(otherSerialSeq100)).ok());
    CHECK_EQ(crossFirewall.replayGuard().trackedKeyCount(), 3u);

    // Replaying the captured session-1 frame is still caught by its own window.
    knxfw::InspectionReport crossReplay =
        crossFirewall.inspect(knxfw::ByteView(sess1Seq100));
    CHECK_EQ(crossReplay.error, knxfw::ErrorCode::ReplayDetected);
}

KNX_TEST(test_replay_guard_window_semantics_direct) {
    knxfw::ReplayGuard guard(4);
    const auto& serial = kLightingGatewaySerial;

    CHECK_EQ(guard.checkAndCommit(1, serial, 5), knxfw::ErrorCode::Ok);
    CHECK_EQ(guard.checkAndCommit(1, serial, 5),
             knxfw::ErrorCode::ReplayDetected);

    // Different composite keys start fresh windows.
    CHECK_EQ(guard.checkAndCommit(2, serial, 5), knxfw::ErrorCode::Ok);
    CHECK_EQ(guard.checkAndCommit(1, kFireControllerSerial, 5),
             knxfw::ErrorCode::Ok);

    // Window W=4 around highWater=12 keeps slots [9..12].
    CHECK_EQ(guard.checkAndCommit(1, serial, 10), knxfw::ErrorCode::Ok);
    CHECK_EQ(guard.checkAndCommit(1, serial, 12), knxfw::ErrorCode::Ok);
    CHECK_EQ(guard.checkAndCommit(1, serial, 11), knxfw::ErrorCode::Ok);
    CHECK_EQ(guard.checkAndCommit(1, serial, 11),
             knxfw::ErrorCode::ReplayDetected);
    // 8 is outside [9..12]: stale.
    CHECK_EQ(guard.checkAndCommit(1, serial, 8),
             knxfw::ErrorCode::ReplayDetected);
    // 9 is the window floor and was not seen yet: accepted.
    CHECK_EQ(guard.checkAndCommit(1, serial, 9), knxfw::ErrorCode::Ok);

    // Saturation constant is rejected for every key.
    CHECK_EQ(guard.checkAndCommit(1, serial,
                                  knxfw::kSequenceIdentifierMax),
             knxfw::ErrorCode::SequenceSaturated);

    guard.reset();
    CHECK_EQ(guard.trackedKeyCount(), 0u);
}
