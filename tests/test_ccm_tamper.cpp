// Scenario 3: any modification of the complete outer header covered by the
// CCM associated data (Session ID, Sequence, Serial, Message Tag, and the
// KNXnet/IP header fields that survive structural checks), or of the
// ciphertext/MAC, must fail the injected AES-128-CCM verification.

#include "knx_firewall/knx_firewall.hpp"
#include "support/frame_builder.hpp"
#include "support/test_framework.hpp"

#include <cstdint>
#include <vector>

using namespace knxtest;
using knxfw::Byte;

namespace {

knxfw::ByteVector mutated(const knxfw::ByteVector& frame,
                           std::size_t offset, Byte xorMask) {
    knxfw::ByteVector copy = frame;
    copy[offset] = static_cast<Byte>(copy[offset] ^ xorMask);
    return copy;
}

}  // namespace

KNX_TEST(SCENARIO_3_ccm_associated_data_tamper_blocked) {
    knxfw::KnxFirewall firewall(makeCcmCallback(kTestSessionKey), 16);

    const CemiSpec cemi;  // default valid group write to 1/1/1
    const knxfw::ByteVector frame = buildSecuredCemi(
        cemi, 1234, 0x0001, kLightingGatewaySerial, 0x0001,
        kTestSessionKey);

    // Sanity: the untampered frame verifies.
    CHECK(firewall.inspect(knxfw::ByteView(frame)).ok());

    // Tamper each region of the 22-octet AAD that is not rejected by the
    // structural decoder before the crypto stage.
    const struct TamperCase {
        std::size_t offset;
        const char* label;
    } aadCases[] = {
        {6, "Session ID"},
        {8, "Sequence Identifier high byte"},
        {10, "Sequence Identifier middle byte"},
        {14, "Serial Number first byte"},
        {19, "Serial Number last byte"},
        {20, "Message Tag high byte"},
        {21, "Message Tag low byte"},
    };

    for (const TamperCase& testCase : aadCases) {
        const knxfw::ByteVector tampered =
            mutated(frame, testCase.offset, 0x01);
        const knxfw::InspectionReport report =
            firewall.inspect(knxfw::ByteView(tampered));
        CHECK_EQ(report.error, knxfw::ErrorCode::CcmAuthenticationFailed);
    }

    // Tamper with the encrypted frame body (first cEMI byte).
    const knxfw::ByteVector cipherTampered = mutated(frame, 22, 0x01);
    CHECK_EQ(firewall.inspect(knxfw::ByteView(cipherTampered)).error,
             knxfw::ErrorCode::CcmAuthenticationFailed);

    // Tamper with the trailing 16-octet MAC.
    const knxfw::ByteVector macTampered =
        mutated(frame, frame.size() - 1, 0xFF);
    CHECK_EQ(firewall.inspect(knxfw::ByteView(macTampered)).error,
             knxfw::ErrorCode::CcmAuthenticationFailed);

    // Truncating the MAC by one byte changes the declared length consistency
    // and is rejected structurally; removing the whole MAC region likewise.
    knxfw::ByteVector missingMac(frame.begin(), frame.end() - 16);
    const knxfw::InspectionReport missingReport =
        firewall.inspect(knxfw::ByteView(missingMac));
    CHECK(missingReport.error != knxfw::ErrorCode::Ok);
}

KNX_TEST(test_ccm_failure_does_not_advance_replay_window) {
    knxfw::KnxFirewall firewall(makeCcmCallback(kTestSessionKey), 16);

    const knxfw::ByteVector frame = buildSecuredCemi(
        CemiSpec{}, 500, 0x0001, kLightingGatewaySerial, 0x0001);

    // A ciphertext-tampered frame keeps the same outer identity/sequence but
    // fails crypto before any replay state is committed.
    const knxfw::ByteVector tampered = mutated(frame, 22, 0x01);
    CHECK_EQ(firewall.inspect(knxfw::ByteView(tampered)).error,
             knxfw::ErrorCode::CcmAuthenticationFailed);

    // The authentic frame with the same sequence must still be accepted: the
    // failed attempt must not have committed the sequence to the window.
    CHECK(firewall.inspect(knxfw::ByteView(frame)).ok());
}
