// Counter overflow / exhaustion tests (requirement: counter touching
// 0xFFFFFFFF must be rejected, trigger re-attachment, and never allow keystream
// wrap reuse).
#include "test_framework.hpp"
#include "test_helpers.hpp"

#include "mioty/ctr.hpp"

using namespace mioty;
using namespace mioty_test;

namespace {

Fragment oneFragment(std::uint16_t telegramId, const std::string& payload) {
    Fragment fragment;
    fragment.telegramId = telegramId;
    fragment.total = 1;
    fragment.index = 0;
    fragment.data.assign(payload.begin(), payload.end());
    return fragment;
}

Bytes encodeFragmentBytes(const Fragment& fragment) {
    Bytes plain;
    MIOTY_CHECK(encodeFragment(fragment, plain) == Error::Ok);
    return plain;
}

} // namespace

MIOTY_TEST_CASE(overflow_allocator_boundary_refuses_max_without_wrap) {
    CounterAllocator allocator(0xFFFFFFFEu);
    std::uint32_t counter = 0;
    MIOTY_CHECK(allocator.allocate(counter) == Error::Ok);
    MIOTY_CHECK_EQ(counter, 0xFFFFFFFEu);
    MIOTY_CHECK(allocator.allocate(counter) == Error::CounterExhausted);
    MIOTY_CHECK_EQ(counter, 0xFFFFFFFEu);
    MIOTY_CHECK_EQ(allocator.next(), COUNTER_EXHAUSTED);

    // The counter block builder still encodes the boundary values distinctly.
    const Eui64 eui = euiFromHex("0200000000000001");
    auto nearMax = makeCtrCounterBlock(eui, 0xFFFFFFFEu, Direction::Uplink, 0);
    auto maxSentinel = makeCtrCounterBlock(eui, COUNTER_EXHAUSTED, Direction::Uplink, 0);
    MIOTY_CHECK(nearMax[11] == 0xFE);
    MIOTY_CHECK(maxSentinel[8] == 0xFF);
    MIOTY_CHECK(maxSentinel[11] == 0xFF);
    MIOTY_CHECK(nearMax != maxSentinel);
}

MIOTY_TEST_CASE(overflow_max_counter_frame_rejected_and_reattach_triggered) {
    LinkedPair pair = makeLinkedPair();
    completeAttachHandshake(pair);

    // Seed a half-assembled uplink telegram so we can verify cleanup/rollback.
    Fragment partial;
    partial.telegramId = 0x2000;
    partial.total = 2;
    partial.index = 0;
    partial.data = Bytes{'H', 'A', 'L', 'F'};
    ReceiveOutcome partialOutcome = deliverUplinkFragment(pair, partial);
    MIOTY_CHECK(partialOutcome.ok());
    MIOTY_CHECK(pair.base->reassembly().pendingFragmentCount(pair.eui, 0x2000) == 1);

    TerminalSession* session = pair.base->session(pair.eui);
    const std::uint32_t windowMaxBefore = session->rxWindow().maxCounter();
    MIOTY_CHECK_EQ(windowMaxBefore, 1u); // attach request = 0, partial fragment = 1

    // Inject an authentic frame whose Packet Counter is the exhaustion sentinel.
    const Bytes maxPlain = encodeFragmentBytes(oneFragment(0x2001, "MAX"));
    auto maxWire = sealFrame(pair.key, FrameType::UplinkData, Direction::Uplink,
                             pair.eui, pair.shortAddress, COUNTER_EXHAUSTED, maxPlain);
    MIOTY_CHECK(maxWire.ok());

    ReceiveOutcome outcome = pair.base->receive(maxWire.value(), pair.clockMs);
    MIOTY_CHECK(outcome.code == Error::CounterExhausted);
    MIOTY_CHECK(outcome.reattachRequired);
    MIOTY_CHECK_EQ(outcome.counter, COUNTER_EXHAUSTED);

    // Mandated side effects: session forced to DETACHED with re-attach latch,
    // half-packet assembly discarded, replay window not advanced to MAX.
    MIOTY_CHECK(session->fsm().state() == SessionState::Detached);
    MIOTY_CHECK(session->fsm().reattachRequired());
    MIOTY_CHECK(pair.base->reassembly().groupCount() == 0);
    MIOTY_CHECK_EQ(session->rxWindow().maxCounter(), windowMaxBefore);
    MIOTY_CHECK(!session->rxWindow().contains(COUNTER_EXHAUSTED));

    // The same sentinel frame is still rejected on a second attempt.
    ReceiveOutcome second = pair.base->receive(maxWire.value(), pair.clockMs);
    MIOTY_CHECK(second.code == Error::CounterExhausted);
}

MIOTY_TEST_CASE(overflow_reattach_with_rotated_key_restores_service) {
    LinkedPair pair = makeLinkedPair();
    completeAttachHandshake(pair);

    const Bytes oldKey = pair.key;
    const Bytes newKey = hexToBytes("fedcba9876543210fedcba9876543210");

    // Simulate the exhaustion event on the base station side.
    const Bytes maxPlain = encodeFragmentBytes(oneFragment(0x2100, "X"));
    auto maxWire = sealFrame(oldKey, FrameType::UplinkData, Direction::Uplink,
                             pair.eui, pair.shortAddress, COUNTER_EXHAUSTED, maxPlain);
    ReceiveOutcome exhausted = pair.base->receive(maxWire.value(), pair.clockMs);
    MIOTY_CHECK(exhausted.code == Error::CounterExhausted);

    // Re-attachment installs a fresh session key on both peers and resets the
    // monotonic state, so counter restart at 0 never reuses a keystream.
    MIOTY_CHECK(pair.base->beginReattach(pair.eui, newKey) == Error::Ok);
    MIOTY_CHECK(pair.terminal->beginTerminalReattach(newKey) == Error::Ok);
    MIOTY_CHECK(pair.base->session(pair.eui)->fsm().state() == SessionState::Unattached);
    MIOTY_CHECK(pair.terminal->selfSession()->fsm().state() == SessionState::Unattached);

    Bytes oldKeystream, newKeystream;
    const Bytes zeroBlock(16, 0);
    MIOTY_CHECK(aes128CtrCrypt(oldKey, pair.eui, 0, Direction::Uplink, zeroBlock,
                               oldKeystream) == Error::Ok);
    MIOTY_CHECK(aes128CtrCrypt(newKey, pair.eui, 0, Direction::Uplink, zeroBlock,
                               newKeystream) == Error::Ok);
    MIOTY_CHECK(oldKeystream != newKeystream);

    completeAttachHandshake(pair);

    Fragment first;
    first.telegramId = 0x3000;
    first.total = 2;
    first.index = 0;
    first.data = Bytes{'R', 'E', '-', 'K'};
    Fragment second;
    second.telegramId = 0x3000;
    second.total = 2;
    second.index = 1;
    second.data = Bytes{'E', 'Y', 'S'};

    ReceiveOutcome o0 = deliverUplinkFragment(pair, first);
    MIOTY_CHECK(o0.ok());
    ReceiveOutcome o1 = deliverUplinkFragment(pair, second);
    MIOTY_CHECK(o1.ok());
    MIOTY_CHECK(o1.message.has_value());
    MIOTY_CHECK_BYTES_EQ(o1.message->data, 'R', 'E', '-', 'K', 'E', 'Y', 'S');

    // Frames sealed with the exhausted association's old key are now rejected.
    const Bytes oldFramePlain = encodeFragmentBytes(oneFragment(0x3001, "OLDKEY"));
    auto oldWire = sealFrame(oldKey, FrameType::UplinkData, Direction::Uplink,
                             pair.eui, pair.shortAddress, 7, oldFramePlain);
    ReceiveOutcome oldRejected = pair.base->receive(oldWire.value(), pair.clockMs);
    MIOTY_CHECK(oldRejected.code == Error::CmacInvalid);
}

MIOTY_TEST_CASE(overflow_high_watermark_window_tracks_32bit_counters) {
    LinkedPair pair = makeLinkedPair();
    completeAttachHandshake(pair);

    Fragment high = oneFragment(0x2200, "HIGH");
    auto highFrame = pair.terminal->buildDataWithCounter(pair.eui, high, 0xFFFFFFFEu);
    MIOTY_CHECK(highFrame.ok());

    ReceiveOutcome first = pair.base->receive(highFrame.value(), pair.clockMs);
    MIOTY_CHECK(first.ok());
    MIOTY_CHECK(pair.base->session(pair.eui)->rxWindow().maxCounter() == 0xFFFFFFFEu);

    // Identical high-counter frame is a replay.
    ReceiveOutcome replay = pair.base->receive(highFrame.value(), pair.clockMs);
    MIOTY_CHECK(replay.code == Error::CounterReplay);

    // A slightly lower out-of-order counter inside the window is accepted.
    Fragment lower = oneFragment(0x2201, "LOW");
    auto lowerFrame = pair.terminal->buildDataWithCounter(pair.eui, lower, 0xFFFFFFFDu);
    MIOTY_CHECK(lowerFrame.ok());
    ReceiveOutcome lowerOut = pair.base->receive(lowerFrame.value(), pair.clockMs);
    MIOTY_CHECK(lowerOut.ok());

    // The sentinel is still treated as exhaustion, not as a normal counter.
    const Bytes sentinelPlain = encodeFragmentBytes(oneFragment(0x2202, "MAX"));
    auto sentinel = sealFrame(pair.key, FrameType::UplinkData, Direction::Uplink,
                              pair.eui, pair.shortAddress, COUNTER_EXHAUSTED,
                              sentinelPlain);
    ReceiveOutcome sentinelOut = pair.base->receive(sentinel.value(), pair.clockMs);
    MIOTY_CHECK(sentinelOut.code == Error::CounterExhausted);
    MIOTY_CHECK(pair.base->session(pair.eui)->fsm().state() == SessionState::Detached);
}
