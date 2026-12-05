#pragma once

#include "test_framework.hpp"

#include "mioty/mioty.hpp"

#include <memory>

namespace mioty_test {

struct LinkedPair {
    mioty::Eui64 eui = mioty::euiFromHex("0200000000000001");
    std::uint16_t shortAddress = 0x1234;
    mioty::Bytes key = mioty::hexToBytes("000102030405060708090a0b0c0d0e0f");
    std::unique_ptr<mioty::SecureLink> base;
    std::unique_ptr<mioty::SecureLink> terminal;
    std::int64_t clockMs = 1000;

    void advance(std::int64_t deltaMs) { clockMs += deltaMs; }
};

inline LinkedPair makeLinkedPair(std::int64_t reassemblyTimeoutMs = 5000) {
    LinkedPair pair;

    mioty::LinkConfig baseConfig;
    baseConfig.role = mioty::LinkRole::BaseStation;
    baseConfig.reassemblyTimeoutMs = reassemblyTimeoutMs;
    baseConfig.terminals.push_back(
        mioty::TerminalCredential{pair.eui, pair.shortAddress, pair.key});
    pair.base = std::make_unique<mioty::SecureLink>(std::move(baseConfig));

    mioty::LinkConfig terminalConfig;
    terminalConfig.role = mioty::LinkRole::Terminal;
    terminalConfig.reassemblyTimeoutMs = reassemblyTimeoutMs;
    terminalConfig.selfEui = pair.eui;
    terminalConfig.selfShortAddress = pair.shortAddress;
    terminalConfig.selfKey = pair.key;
    pair.terminal = std::make_unique<mioty::SecureLink>(std::move(terminalConfig));

    return pair;
}

// Run the full UNATTACHED -> ATTACH_REQUEST -> ATTACHED handshake.
inline void completeAttachHandshake(LinkedPair& pair) {
    auto request = pair.terminal->buildAttachRequest();
    MIOTY_CHECK(request.ok());

    mioty::ReceiveOutcome requestOutcome = pair.base->receive(request.value(), pair.clockMs);
    MIOTY_CHECK(requestOutcome.ok());
    MIOTY_CHECK(requestOutcome.type == mioty::FrameType::AttachRequest);
    MIOTY_CHECK(pair.base->session(pair.eui)->fsm().state() ==
                mioty::SessionState::AttachRequest);

    auto accept = pair.base->buildAttachAccept(pair.eui);
    MIOTY_CHECK(accept.ok());

    mioty::ReceiveOutcome acceptOutcome =
        pair.terminal->receive(accept.value(), pair.clockMs);
    MIOTY_CHECK(acceptOutcome.ok());
    MIOTY_CHECK(acceptOutcome.type == mioty::FrameType::AttachAccept);
    MIOTY_CHECK(pair.terminal->selfSession()->fsm().state() ==
                mioty::SessionState::Attached);
}

// Build and deliver one uplink fragment from the terminal to the base station.
inline mioty::ReceiveOutcome deliverUplinkFragment(LinkedPair& pair,
                                                   const mioty::Fragment& fragment) {
    auto frame = pair.terminal->buildData(pair.eui, fragment);
    MIOTY_CHECK(frame.ok());
    return pair.base->receive(frame.value(), pair.clockMs);
}

} // namespace mioty_test
