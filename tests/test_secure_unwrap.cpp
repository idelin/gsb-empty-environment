// Scenario 1 (and structural hardening): a legitimately encrypted Secure
// Wrapper from the lighting gateway is unwrapped, its CCM MIC verified by the
// injected callback, its replay window accepts the sequence, and the inner
// cEMI L_Data frame is decoded field by field.

#include "knx_firewall/knx_firewall.hpp"
#include "support/frame_builder.hpp"
#include "support/test_framework.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

using namespace knxtest;
using knxfw::Byte;

KNX_TEST(SCENARIO_1_legal_tunnel_unwrap) {
    knxfw::KnxFirewall firewall(makeCcmCallback(kTestSessionKey), 16);

    CemiSpec cemi;
    cemi.sourceAddress = kLightingGatewayAddress;
    cemi.destinationAddress = kLightingGroupA;
    cemi.additionalInfo.push_back(makeTlv(0x03, {0xAA, 0xBB}));
    cemi.additionalInfo.push_back(makeTlv(0x05, {0x01}));
    const knxfw::ByteVector expectedCemi = buildCemiFrame(cemi);
    const knxfw::ByteVector frame = buildSecureWrapperFrame(
        WrapperSpec{0x0001, 42, kLightingGatewaySerial, 0x0007,
                    kTestSessionKey, expectedCemi});

    const knxfw::InspectionReport report =
        firewall.inspect(knxfw::ByteView(frame));

    CHECK(report.ok());
    if (!report.ok()) {
        std::fprintf(stderr, "unexpected error: %s (%s)\n",
                     knxfw::errorCodeToString(report.error),
                     report.errorDetail.c_str());
    }

    // Outer KNXnet/IP header.
    CHECK_EQ(report.wrapper.header.headerLength,
             knxfw::kKnxnetIpHeaderLength);
    CHECK_EQ(report.wrapper.header.protocolVersion,
             knxfw::kKnxnetIpProtocolVersion);
    CHECK_EQ(report.wrapper.header.serviceType,
             knxfw::kServiceTypeSecureWrapper);
    CHECK_EQ(report.wrapper.header.totalLength,
             static_cast<std::uint16_t>(frame.size()));

    // Secure Wrapper fields.
    CHECK_EQ(report.wrapper.fields.sessionId, 0x0001u);
    CHECK_EQ(report.wrapper.fields.sequence, 42ULL);
    CHECK(report.wrapper.fields.serial == kLightingGatewaySerial);
    CHECK_EQ(report.wrapper.fields.messageTag, 0x0007u);

    // Decrypted payload is exactly the inner cEMI frame.
    CHECK(report.plaintext == expectedCemi);

    // cEMI decoding.
    CHECK_EQ(report.cemi.messageCode,
             knxfw::kCemiMessageCodeLDataReq);
    CHECK(report.cemi.isLDataFamily());
    CHECK_EQ(report.cemi.additionalInfo.size(), 2u);
    CHECK_EQ(report.cemi.additionalInfo[0].type, 0x03);
    CHECK(report.cemi.additionalInfo[0].data ==
          (knxfw::ByteVector{0xAA, 0xBB}));
    CHECK_EQ(report.cemi.additionalInfo[1].type, 0x05);
    CHECK(report.cemi.additionalInfo[1].data ==
          (knxfw::ByteVector{0x01}));
    CHECK_EQ(report.cemi.controlField1, 0xBC);
    CHECK_EQ(report.cemi.controlField2, 0xE0);
    CHECK(report.cemi.isGroupDestination());
    CHECK_EQ(report.cemi.hopCount(), 6);
    CHECK_EQ(report.cemi.sourceAddress, kLightingGatewayAddress);
    CHECK_EQ(report.cemi.destinationAddress, kLightingGroupA);
    CHECK_EQ(report.cemi.npduLength, 2);
    CHECK_EQ(report.cemi.npdu.size(), 2u);
    CHECK(report.cemi.npdu[0] == 0x00);
    CHECK(report.cemi.npdu[1] == 0x81);

    // Address helpers round-trip the documented encodings.
    CHECK_EQ(knxfw::encodePhysicalAddress(1, 1, 1), 0x1101u);
    CHECK_EQ(knxfw::encodeGroupAddress3Level(1, 1, 1), 0x0901u);
    CHECK_EQ(knxfw::encodeGroupAddress3Level(3, 1, 1), 0x1901u);
}

KNX_TEST(test_iso22510_nonce_and_full_outer_aad_assembly) {
    knxfw::ByteVector capturedNonce;
    knxfw::ByteVector capturedAad;
    bool callbackInvoked = false;

    const knxfw::CcmVerifyDecryptCallback realCallback =
        makeCcmCallback(kTestSessionKey);
    const knxfw::CcmVerifyDecryptCallback capturingCallback =
        [&](const knxfw::CcmVerificationRequest& request,
            knxfw::ByteVector& plaintext) -> bool {
            callbackInvoked = true;
            capturedNonce.assign(request.nonce.data(),
                                 request.nonce.data() + request.nonce.size());
            capturedAad.assign(request.associatedData.data(),
                               request.associatedData.data() +
                                   request.associatedData.size());
            return realCallback(request, plaintext);
        };

    knxfw::KnxFirewall firewall(capturingCallback, 16);
    const knxfw::ByteVector frame =
        buildSecuredCemi(CemiSpec{}, 77, 0x0009, kLightingGatewaySerial,
                         0x00AB, kTestSessionKey);

    const knxfw::InspectionReport report =
        firewall.inspect(knxfw::ByteView(frame));
    CHECK(report.ok());
    CHECK(callbackInvoked);

    // AAD is the complete 22-octet outer header.
    CHECK_EQ(capturedAad.size(), knxfw::kOuterHeaderSize);
    CHECK(capturedAad == knxfw::ByteVector(frame.begin(), frame.begin() + 22));

    // Nonce is the 14-octet Sequence || Serial || MessageTag concatenation.
    CHECK_EQ(capturedNonce.size(), knxfw::kIso22510NonceSize);
    CHECK(capturedNonce ==
          knxfw::ByteVector(frame.begin() + 8, frame.begin() + 22));

    knxfw::SecureWrapperFields fields;
    fields.sessionId = 0x0009;
    fields.sequence = 77;
    fields.serial = kLightingGatewaySerial;
    fields.messageTag = 0x00AB;
    const auto expectedNonce = knxfw::buildIso22510Nonce(fields);
    CHECK(knxfw::ByteView(capturedNonce) ==
          knxfw::ByteView(knxfw::ByteVector(expectedNonce.begin(),
                                            expectedNonce.end())));

    // Explicit field placement inside the nonce.
    CHECK(knxfw::beLoadU48(capturedNonce.data()) == 77ULL);
    CHECK(std::equal(capturedNonce.begin() + 6, capturedNonce.begin() + 12,
                     kLightingGatewaySerial.begin()));
    CHECK(knxfw::beLoadU16(capturedNonce.data() + 12) == 0x00ABu);
}

KNX_TEST(test_outer_header_rejects_truncation_and_fixed_field_tampering) {
    knxfw::KnxFirewall firewall(makeCcmCallback(kTestSessionKey), 16);
    const knxfw::ByteVector valid = buildSecuredCemi(CemiSpec{}, 1, 1,
                                                     kLightingGatewaySerial);

    auto expectError = [&](const knxfw::ByteVector& bytes,
                           knxfw::ErrorCode expected) {
        const knxfw::InspectionReport report =
            firewall.inspect(knxfw::ByteView(bytes));
        CHECK(!report.ok());
        CHECK_EQ(report.error, expected);
    };

    // Empty buffer.
    expectError({}, knxfw::ErrorCode::BufferTooShort);

    // Six-byte header declaring Total Length 6 but no wrapper/MAC.
    expectError({0x06, 0x10, 0x09, 0x50, 0x00, 0x06},
                knxfw::ErrorCode::BufferTooShort);

    // Header Length tampered (0x05 instead of 0x06).
    knxfw::ByteVector badHeaderLength = valid;
    badHeaderLength[0] = 0x05;
    expectError(badHeaderLength, knxfw::ErrorCode::BadHeaderLength);

    // Protocol Version tampered (0x11 instead of 0x10).
    knxfw::ByteVector badVersion = valid;
    badVersion[1] = 0x11;
    expectError(badVersion, knxfw::ErrorCode::BadProtocolVersion);

    // Service Type changed away from 0x0950.
    knxfw::ByteVector badService = valid;
    badService[2] = 0x09;
    badService[3] = 0x51;
    expectError(badService, knxfw::ErrorCode::BadServiceType);

    // Total Length field inconsistent with the actual buffer.
    knxfw::ByteVector badLength = valid;
    badLength[5] = static_cast<Byte>(badLength[5] + 1);
    expectError(badLength, knxfw::ErrorCode::TotalLengthMismatch);

    // Buffer truncated mid-frame while the declared length stays intact.
    knxfw::ByteVector truncated(valid.begin(), valid.end() - 4);
    expectError(truncated, knxfw::ErrorCode::TotalLengthMismatch);
}

KNX_TEST(test_missing_ccm_callback_fails_closed) {
    knxfw::KnxFirewall firewall(nullptr, 16);
    const knxfw::ByteVector frame =
        buildSecuredCemi(CemiSpec{}, 1, 1, kLightingGatewaySerial);
    const knxfw::InspectionReport report =
        firewall.inspect(knxfw::ByteView(frame));
    CHECK_EQ(report.error, knxfw::ErrorCode::CryptoCallbackMissing);
}
