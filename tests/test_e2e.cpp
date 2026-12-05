#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace mioty;
using namespace mioty_test;

namespace {

Fragment frag(std::uint16_t id, std::uint8_t total, std::uint8_t index,
              const std::string& payload) {
    Fragment f;
    f.telegramId = id;
    f.total = total;
    f.index = index;
    f.data.assign(payload.begin(), payload.end());
    return f;
}

std::string asString(const Bytes& data) {
    return std::string(reinterpret_cast<const char*>(data.data()), data.size());
}

} // namespace

MIOTY_TEST_CASE(e2e_uplink_out_of_order_reassembly_and_duplicates) {
    LinkedPair pair = makeLinkedPair();
    completeAttachHandshake(pair);

    const std::uint16_t telegramId = 0x7000;
    const std::vector<std::string> parts = {"one", "two", "three", "four"};
    std::vector<Bytes> frames;
    for (std::uint8_t i = 0; i < 4; ++i) {
        auto frame = pair.terminal->buildData(pair.eui, frag(telegramId, 4, i, parts[i]));
        MIOTY_CHECK(frame.ok());
        frames.push_back(frame.value());
    }

    // Deliver in a shuffled order: 2, 0, 3, 1.
    const std::uint8_t order[] = {2, 0, 3, 1};
    ReceiveOutcome finalOut;
    for (std::uint8_t index : order) {
        finalOut = pair.base->receive(frames[index], pair.clockMs);
        MIOTY_CHECK(finalOut.ok());
    }
    MIOTY_CHECK(finalOut.message.has_value());
    MIOTY_CHECK(asString(finalOut.message->data) == "onetwothreefour");

    // Exact duplicate secure frame -> replay window intercepts.
    ReceiveOutcome replay = pair.base->receive(frames[0], pair.clockMs);
    MIOTY_CHECK(replay.code == Error::CounterReplay);

    // Same logical fragment re-sent in a NEW secure frame (new counter) is
    // deduplicated by the reassembly engine.
    auto retransmitted = pair.terminal->buildDataWithCounter(
        pair.eui, frag(telegramId, 4, 0, parts[0]), 100);
    MIOTY_CHECK(retransmitted.ok());
    ReceiveOutcome dupFragment = pair.base->receive(retransmitted.value(), pair.clockMs);
    MIOTY_CHECK(dupFragment.code == Error::DuplicateFragment);
}

MIOTY_TEST_CASE(e2e_downlink_out_of_order_reassembly) {
    LinkedPair pair = makeLinkedPair();
    completeAttachHandshake(pair);

    const std::uint16_t telegramId = 0x7100;
    const std::vector<std::string> parts = {"DL-0", "DL-1", "DL-2"};
    std::vector<Bytes> frames;
    for (std::uint8_t i = 0; i < 3; ++i) {
        auto frame = pair.base->buildData(pair.eui, frag(telegramId, 3, i, parts[i]));
        MIOTY_CHECK(frame.ok());
        frames.push_back(frame.value());
    }

    ReceiveOutcome finalOut;
    const std::uint8_t order[] = {1, 0, 2};
    for (std::uint8_t index : order) {
        finalOut = pair.terminal->receive(frames[index], pair.clockMs);
        MIOTY_CHECK(finalOut.ok());
    }
    MIOTY_CHECK(finalOut.message.has_value());
    MIOTY_CHECK(asString(finalOut.message->data) == "DL-0DL-1DL-2");
    MIOTY_CHECK(pair.terminal->selfSession()->fsm().state() == SessionState::Attached);
}

MIOTY_TEST_CASE(e2e_unknown_eui_and_address_mismatch_rejected) {
    LinkedPair pair = makeLinkedPair();
    completeAttachHandshake(pair);

    const Eui64 stranger = euiFromHex("0200000000000099");
    Bytes plain;
    MIOTY_CHECK(encodeFragment(frag(0x7200, 1, 0, "X"), plain) == Error::Ok);

    auto strangerWire = sealFrame(pair.key, FrameType::UplinkData, Direction::Uplink,
                                  stranger, pair.shortAddress, 1, plain);
    MIOTY_CHECK(strangerWire.ok());
    ReceiveOutcome unknown = pair.base->receive(strangerWire.value(), pair.clockMs);
    MIOTY_CHECK(unknown.code == Error::UnknownEui);

    // Correct EUI/key but a wrong 16-bit short address in the header.
    auto mismatchWire = sealFrame(pair.key, FrameType::UplinkData, Direction::Uplink,
                                  pair.eui, 0xCAFE, 2, plain);
    MIOTY_CHECK(mismatchWire.ok());
    ReceiveOutcome mismatch = pair.base->receive(mismatchWire.value(), pair.clockMs);
    MIOTY_CHECK(mismatch.code == Error::AddressMappingMismatch);

    // State untouched and a genuine frame still works.
    ReceiveOutcome ok = deliverUplinkFragment(pair, frag(0x7201, 1, 0, "OK"));
    MIOTY_CHECK(ok.ok());
    MIOTY_CHECK(ok.message.has_value());
}

MIOTY_TEST_CASE(e2e_detach_clears_state_and_reattach_recovers) {
    LinkedPair pair = makeLinkedPair();
    completeAttachHandshake(pair);

    // Pending uplink half-telegram.
    ReceiveOutcome pending = deliverUplinkFragment(pair, frag(0x7300, 2, 0, "HALF"));
    MIOTY_CHECK(pending.ok());
    MIOTY_CHECK(pair.base->reassembly().groupCount() == 1);

    auto detach = pair.terminal->buildDetach(pair.eui);
    MIOTY_CHECK(detach.ok());
    ReceiveOutcome detachOut = pair.base->receive(detach.value(), pair.clockMs);
    MIOTY_CHECK(detachOut.ok());
    MIOTY_CHECK(detachOut.type == FrameType::Detach);
    MIOTY_CHECK(pair.base->session(pair.eui)->fsm().state() == SessionState::Detached);
    MIOTY_CHECK(pair.base->reassembly().groupCount() == 0);
    MIOTY_CHECK(pair.terminal->selfSession()->fsm().state() == SessionState::Detached);

    // Data cannot be built while detached.
    auto blocked = pair.terminal->buildData(pair.eui, frag(0x7301, 1, 0, "NO"));
    MIOTY_CHECK(!blocked.ok());
    MIOTY_CHECK(blocked.error() == Error::SessionNotAttached);

    // Re-attach over the same provisioned key exercises DETACHED -> ATTACH_REQUEST.
    completeAttachHandshake(pair);

    ReceiveOutcome after = deliverUplinkFragment(pair, frag(0x7302, 1, 0, "BACK"));
    MIOTY_CHECK(after.ok());
    MIOTY_CHECK(after.message.has_value());
    MIOTY_CHECK(asString(after.message->data) == "BACK");
}

MIOTY_TEST_CASE(e2e_reassembly_timeout_through_link) {
    LinkedPair pair = makeLinkedPair(/*reassemblyTimeoutMs=*/1000);
    completeAttachHandshake(pair);

    ReceiveOutcome f0 = deliverUplinkFragment(pair, frag(0x7400, 3, 0, "OLD0"));
    MIOTY_CHECK(f0.ok());
    ReceiveOutcome f1 = deliverUplinkFragment(pair, frag(0x7400, 3, 1, "OLD1"));
    MIOTY_CHECK(f1.ok());

    pair.advance(2000);
    MIOTY_CHECK(pair.base->tick(pair.clockMs) >= 1);
    MIOTY_CHECK(pair.base->reassembly().groupCount() == 0);

    ReceiveOutcome n0 = deliverUplinkFragment(pair, frag(0x7400, 3, 0, "NEW0"));
    MIOTY_CHECK(n0.ok());
    ReceiveOutcome n1 = deliverUplinkFragment(pair, frag(0x7400, 3, 1, "NEW1"));
    MIOTY_CHECK(n1.ok());
    ReceiveOutcome n2 = deliverUplinkFragment(pair, frag(0x7400, 3, 2, "NEW2"));
    MIOTY_CHECK(n2.ok());
    MIOTY_CHECK(n2.message.has_value());
    MIOTY_CHECK(asString(n2.message->data) == "NEW0NEW1NEW2");
}
