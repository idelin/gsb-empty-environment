// Cross-direction reflection and atomic rollback tests. A validly authenticated
// uplink frame must never be accepted by a terminal (and vice versa); rejection
// must leave FSM, replay window and reassembly state byte-for-byte equivalent.
#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace mioty;
using namespace mioty_test;

namespace {

Fragment fragment(std::uint16_t id, std::uint8_t total, std::uint8_t index,
                  const std::string& payload) {
    Fragment f;
    f.telegramId = id;
    f.total = total;
    f.index = index;
    f.data.assign(payload.begin(), payload.end());
    return f;
}

} // namespace

MIOTY_TEST_CASE(reflection_uplink_frame_into_terminal_rolled_back) {
    LinkedPair pair = makeLinkedPair();
    completeAttachHandshake(pair);

    SecureLink& terminal = *pair.terminal;
    SecureLink& base = *pair.base;
    const Eui64& eui = pair.eui;

    // A genuine downlink half-telegram on the terminal (fragment 0 of 2).
    auto down0 = base.buildData(eui, fragment(0x4000, 2, 0, "DOWN0"));
    MIOTY_CHECK(down0.ok());
    ReceiveOutcome down0Out = terminal.receive(down0.value(), pair.clockMs);
    MIOTY_CHECK(down0Out.ok());
    MIOTY_CHECK(down0Out.reasmStatus == ReasmStatus::Accepted);
    MIOTY_CHECK(terminal.reassembly().pendingFragmentCount(eui, 0x4000) == 1);
    const std::uint32_t terminalRxMaxBefore =
        terminal.selfSession()->rxWindow().maxCounter();
    MIOTY_CHECK_EQ(terminalRxMaxBefore, 1u); // AttachAccept counter 0, down fragment counter 1

    // Build a 3-fragment uplink telegram so the captured reflected frame carries
    // a counter (3) absent from the terminal's downlink receive window.
    Bytes reflectedWire;
    for (std::uint8_t i = 0; i < 3; ++i) {
        auto frame = terminal.buildData(eui, fragment(0x4001, 3, i,
                                                      std::string(1, char('A' + i))));
        MIOTY_CHECK(frame.ok());
        ReceiveOutcome bsOut = base.receive(frame.value(), pair.clockMs);
        MIOTY_CHECK(bsOut.ok());
        if (i == 2) reflectedWire = frame.value(); // uplink counter == 3
    }
    MIOTY_CHECK_EQ(terminal.selfSession()->txCounter().next(), 4u); // req(0)+3 data

    // Reflect the authentic uplink frame back into the terminal.
    ReceiveOutcome reflected = terminal.receive(reflectedWire, pair.clockMs);
    MIOTY_CHECK(reflected.code == Error::DirectionReflection);
    MIOTY_CHECK(reflected.direction == Direction::Uplink);

    // Atomic rollback invariants: no FSM change, no window advance, no fragment.
    MIOTY_CHECK(terminal.selfSession()->fsm().state() == SessionState::Attached);
    MIOTY_CHECK_EQ(terminal.selfSession()->rxWindow().maxCounter(), terminalRxMaxBefore);
    MIOTY_CHECK(!terminal.selfSession()->rxWindow().contains(3));
    MIOTY_CHECK(terminal.reassembly().pendingFragmentCount(eui, 0x4000) == 1);

    // The link remains healthy: the second downlink fragment completes the telegram.
    auto down1 = base.buildData(eui, fragment(0x4000, 2, 1, "DOWN1"));
    MIOTY_CHECK(down1.ok());
    ReceiveOutcome down1Out = terminal.receive(down1.value(), pair.clockMs);
    MIOTY_CHECK(down1Out.ok());
    MIOTY_CHECK(down1Out.message.has_value());
    MIOTY_CHECK_BYTES_EQ(down1Out.message->data,
                         'D', 'O', 'W', 'N', '0', 'D', 'O', 'W', 'N', '1');
    MIOTY_CHECK_EQ(terminal.selfSession()->rxWindow().maxCounter(), 2u);
}

MIOTY_TEST_CASE(reflection_downlink_frame_into_base_station_rolled_back) {
    LinkedPair pair = makeLinkedPair();
    completeAttachHandshake(pair);

    SecureLink& base = *pair.base;
    const Eui64& eui = pair.eui;

    // A genuine uplink half-telegram on the base station (fragment 0 of 2).
    ReceiveOutcome up0 = deliverUplinkFragment(pair, fragment(0x5000, 2, 0, "UP0"));
    MIOTY_CHECK(up0.ok());
    MIOTY_CHECK(base.reassembly().pendingFragmentCount(eui, 0x5000) == 1);
    const std::uint32_t baseRxMaxBefore = base.session(eui)->rxWindow().maxCounter();
    MIOTY_CHECK_EQ(baseRxMaxBefore, 1u);

    // Capture an authentic downlink frame (BS -> terminal).
    auto downFrame = base.buildData(eui, fragment(0x5001, 1, 0, "DN"));
    MIOTY_CHECK(downFrame.ok());

    // Reflect it into the base station itself (wrong direction for ingress).
    ReceiveOutcome reflected = base.receive(downFrame.value(), pair.clockMs);
    MIOTY_CHECK(reflected.code == Error::DirectionReflection);
    MIOTY_CHECK(reflected.direction == Direction::Downlink);

    MIOTY_CHECK(base.session(eui)->fsm().state() == SessionState::Attached);
    MIOTY_CHECK_EQ(base.session(eui)->rxWindow().maxCounter(), baseRxMaxBefore);
    MIOTY_CHECK(base.reassembly().pendingFragmentCount(eui, 0x5000) == 1);

    // Genuine follow-up uplink fragment still reassembles correctly.
    ReceiveOutcome up1 = deliverUplinkFragment(pair, fragment(0x5000, 2, 1, "UP1"));
    MIOTY_CHECK(up1.ok());
    MIOTY_CHECK(up1.message.has_value());
    MIOTY_CHECK_BYTES_EQ(up1.message->data, 'U', 'P', '0', 'U', 'P', '1');
}

MIOTY_TEST_CASE(reflection_cmac_failure_reserved_and_reflection_all_atomic) {
    LinkedPair pair = makeLinkedPair();
    completeAttachHandshake(pair);

    SecureLink& base = *pair.base;
    const Eui64& eui = pair.eui;

    // Establish committed state: one pending uplink fragment.
    ReceiveOutcome pending = deliverUplinkFragment(pair, fragment(0x6000, 2, 0, "PEND"));
    MIOTY_CHECK(pending.ok());
    TerminalSession* session = base.session(eui);
    const std::uint32_t maxBefore = session->rxWindow().maxCounter();
    const std::size_t groupsBefore = base.reassembly().groupCount();
    MIOTY_CHECK_EQ(maxBefore, 1u);
    MIOTY_CHECK_EQ(groupsBefore, 1u);

    Bytes plain;
    MIOTY_CHECK(encodeFragment(fragment(0x6001, 1, 0, "GOOD"), plain) == Error::Ok);

    // (a) CMAC failure: flip the tag of an authentic frame.
    auto authentic = sealFrame(pair.key, FrameType::UplinkData, Direction::Uplink, eui,
                               pair.shortAddress, 100, plain);
    MIOTY_CHECK(authentic.ok());
    Bytes badTag = authentic.value();
    badTag[badTag.size() - 1] ^= 0x01;
    ReceiveOutcome cmacFail = base.receive(badTag, pair.clockMs);
    MIOTY_CHECK(cmacFail.code == Error::CmacInvalid);

    // (b) Reserved bits non-zero with a valid CMAC.
    FrameHeader reservedHeader =
        makeHeader(FrameType::UplinkData, Direction::Uplink, eui, pair.shortAddress, 101);
    reservedHeader.flags |= 0x02;
    auto reservedWire = sealFrame(pair.key, reservedHeader, plain);
    MIOTY_CHECK(reservedWire.ok());
    ReceiveOutcome reservedOut = base.receive(reservedWire.value(), pair.clockMs);
    MIOTY_CHECK(reservedOut.code == Error::ReservedBitsSet);

    // (c) Cross-direction reflection: a downlink frame delivered to the BS.
    auto downWire = base.buildData(eui, fragment(0x6002, 1, 0, "DN"));
    MIOTY_CHECK(downWire.ok());
    ReceiveOutcome reflectOut = base.receive(downWire.value(), pair.clockMs);
    MIOTY_CHECK(reflectOut.code == Error::DirectionReflection);

    // Every rejection must leave all state exactly as before.
    MIOTY_CHECK(session->fsm().state() == SessionState::Attached);
    MIOTY_CHECK_EQ(session->rxWindow().maxCounter(), maxBefore);
    MIOTY_CHECK_EQ(base.reassembly().groupCount(), groupsBefore);
    MIOTY_CHECK(base.reassembly().pendingFragmentCount(eui, 0x6000) == 1);

    // The legitimate completion fragment is still accepted and reassembled.
    ReceiveOutcome done = deliverUplinkFragment(pair, fragment(0x6000, 2, 1, "DONE"));
    MIOTY_CHECK(done.ok());
    MIOTY_CHECK(done.message.has_value());
    MIOTY_CHECK_BYTES_EQ(done.message->data, 'P', 'E', 'N', 'D', 'D', 'O', 'N', 'E');
}

MIOTY_TEST_CASE(reflection_replayed_identical_frame_is_replay_not_delivered) {
    LinkedPair pair = makeLinkedPair();
    completeAttachHandshake(pair);

    Fragment f = fragment(0x6100, 1, 0, "ONCE");
    auto frame = pair.terminal->buildData(pair.eui, f);
    MIOTY_CHECK(frame.ok());

    ReceiveOutcome first = pair.base->receive(frame.value(), pair.clockMs);
    MIOTY_CHECK(first.ok());
    MIOTY_CHECK(first.message.has_value());

    // Exact radio-level duplicate (same counter + tag) is anti-replay rejected.
    ReceiveOutcome duplicate = pair.base->receive(frame.value(), pair.clockMs);
    MIOTY_CHECK(duplicate.code == Error::CounterReplay);
    MIOTY_CHECK(!duplicate.message.has_value());
}
