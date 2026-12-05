// Minimal end-to-end demonstration of the MIOTY TS-UNB secure frame component:
// attach handshake, out-of-order sub-packet reassembly, cross-direction
// reflection rejection and counter-exhaustion re-attachment.
#include "mioty/mioty.hpp"

#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

using namespace mioty;

namespace {

int failures = 0;

void check(bool condition, const std::string& what) {
    std::cout << (condition ? "[ OK ] " : "[FAIL] ") << what << '\n';
    if (!condition) ++failures;
}

Fragment makeFragment(std::uint16_t id, std::uint8_t total, std::uint8_t index,
                     const std::string& payload) {
    Fragment f;
    f.telegramId = id;
    f.total = total;
    f.index = index;
    f.data.assign(payload.begin(), payload.end());
    return f;
}

std::string toString(const Bytes& data) {
    return std::string(reinterpret_cast<const char*>(data.data()), data.size());
}

} // namespace

int main() {
    const Eui64 eui = euiFromHex("02:00:00:00:00:00:00:01");
    const std::uint16_t shortAddress = 0x1234;
    const Bytes key = hexToBytes("000102030405060708090a0b0c0d0e0f");
    std::int64_t clock = 1000;

    LinkConfig baseConfig;
    baseConfig.role = LinkRole::BaseStation;
    baseConfig.terminals.push_back(TerminalCredential{eui, shortAddress, key});
    SecureLink base(baseConfig);

    LinkConfig terminalConfig;
    terminalConfig.role = LinkRole::Terminal;
    terminalConfig.selfEui = eui;
    terminalConfig.selfShortAddress = shortAddress;
    terminalConfig.selfKey = key;
    SecureLink terminal(terminalConfig);

    std::cout << "== MIOTY TS-UNB secure frame demo ==\n";

    auto request = terminal.buildAttachRequest();
    check(request.ok(), "terminal builds ATTACH_REQUEST");
    ReceiveOutcome requestOut = base.receive(request.value(), clock);
    check(requestOut.ok(), "base station accepts ATTACH_REQUEST");

    auto accept = base.buildAttachAccept(eui);
    check(accept.ok(), "base station builds ATTACH_ACCEPT");
    ReceiveOutcome acceptOut = terminal.receive(accept.value(), clock);
    check(acceptOut.ok(), "terminal accepts ATTACH_ACCEPT");
    check(terminal.selfSession()->fsm().state() == SessionState::Attached,
          "session state is ATTACHED");

    // Split one telegram into three sub-packets and deliver them out of order.
    const std::vector<std::string> parts = {"MIOTY-", "TS-UNB-", "SECURE"};
    std::vector<Bytes> frames;
    for (std::uint8_t i = 0; i < 3; ++i) {
        auto frame = terminal.buildData(eui, makeFragment(0x1000, 3, i, parts[i]));
        check(frame.ok(), "seal uplink sub-packet " + std::to_string(i));
        frames.push_back(frame.value());
    }

    ReceiveOutcome last;
    const std::uint8_t order[] = {2, 0, 1};
    for (std::uint8_t index : order) {
        last = base.receive(frames[index], clock);
        check(last.ok(), "receive sub-packet index " + std::to_string(index));
    }
    check(last.message.has_value(), "telegram reassembled");
    if (last.message.has_value()) {
        std::cout << "       reassembled payload: \"" << toString(last.message->data)
                  << "\"\n";
        check(toString(last.message->data) == "MIOTY-TS-UNB-SECURE",
              "reassembled payload matches");
    }

    // Reflection: feed an authentic uplink frame back into the terminal.
    ReceiveOutcome reflected = terminal.receive(frames[2], clock);
    check(reflected.code == Error::DirectionReflection,
          "cross-direction reflection rejected (" +
              std::string(errorToString(reflected.code)) + ")");
    check(terminal.selfSession()->fsm().state() == SessionState::Attached,
          "terminal state unchanged after reflection");

    // Counter exhaustion sentinel forces re-attachment.
    Bytes sentinelPlain;
    encodeFragment(makeFragment(0x2000, 1, 0, "MAX"), sentinelPlain);
    auto sentinel = sealFrame(key, FrameType::UplinkData, Direction::Uplink, eui,
                             shortAddress, COUNTER_EXHAUSTED, sentinelPlain);
    ReceiveOutcome exhausted = base.receive(sentinel.value(), clock);
    check(exhausted.code == Error::CounterExhausted,
          "counter 0xFFFFFFFF rejected (" + std::string(errorToString(exhausted.code)) + ")");
    check(exhausted.reattachRequired, "re-attachment requested");
    check(base.session(eui)->fsm().state() == SessionState::Detached,
          "session moved to DETACHED for re-attach");

    std::cout << (failures == 0 ? "\nDemo completed successfully.\n"
                                : "\nDemo reported failures.\n");
    return failures == 0 ? 0 : 1;
}
