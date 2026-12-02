// Scenario 4: the inner cEMI Additional Information is a variable-length TLV
// chain; every TLV header and data extent is bounds-checked against both the
// declared Additional Information Length and the payload buffer. Truncated /
// overrunning TLV chains are rejected, including through the full secured
// tunnel pipeline.

#include "knx_firewall/knx_firewall.hpp"
#include "support/frame_builder.hpp"
#include "support/test_framework.hpp"

#include <cstdint>
#include <vector>

using namespace knxtest;
using knxfw::Byte;

namespace {

knxfw::CemiParseResult parseBytes(const knxfw::ByteVector& bytes) {
    return knxfw::parseCemiFrame(knxfw::ByteView(bytes));
}

}  // namespace

KNX_TEST(SCENARIO_4_cemi_additional_info_tlv_out_of_bounds_blocked) {
    // 1) TLV length field claims 5 data bytes but the declared 5-byte chain
    //    only contains 3 data bytes after the TLV header.
    const knxfw::ByteVector tlvDataOverrun = {
        0x11, 0x05,              // L_Data.req; AddInfoLength = 5
        0x02, 0x05, 0x00, 0x00, 0x00,  // TLV type=2 len=5, chain ends
        0xBC, 0xE0, 0x11, 0x01, 0x09, 0x01, 0x02, 0x00, 0x81};
    CHECK_EQ(parseBytes(tlvDataOverrun).error,
             knxfw::ErrorCode::CemiAdditionalInfoTruncated);

    // 2) Odd chain leaves a single trailing byte that cannot form a TLV header.
    const knxfw::ByteVector trailingByte = {
        0x11, 0x03, 0x01, 0x00, 0xFF,
        0xBC, 0xE0, 0x11, 0x01, 0x09, 0x01, 0x02, 0x00, 0x81};
    CHECK_EQ(parseBytes(trailingByte).error,
             knxfw::ErrorCode::CemiAdditionalInfoTruncated);

    // 3) Declared AddInfoLength extends beyond the whole payload.
    const knxfw::ByteVector addInfoLengthOverrun = {0x11, 0x20, 0x01};
    CHECK_EQ(parseBytes(addInfoLengthOverrun).error,
             knxfw::ErrorCode::CemiAdditionalInfoTruncated);

    // 4) Fixed L_Data tail is short (no NPDU Length byte region complete).
    const knxfw::ByteVector shortTail = {
        0x11, 0x00, 0xBC, 0xE0, 0x11, 0x01, 0x09, 0x01};
    CHECK_EQ(parseBytes(shortTail).error, knxfw::ErrorCode::CemiTruncated);

    // 5) Declared NPDU length runs past the payload end.
    const knxfw::ByteVector npduOverrun = {
        0x11, 0x00, 0xBC, 0xE0, 0x11, 0x01, 0x09, 0x01, 0x05, 0x00};
    CHECK_EQ(parseBytes(npduOverrun).error, knxfw::ErrorCode::CemiTruncated);

    // 6) Reserved bit in Control Field 1 is set.
    CemiSpec reservedCtrl;
    reservedCtrl.controlField1 = 0xFE;  // bit 6 (0x40) tampered
    const knxfw::ByteVector reservedCemi = buildCemiFrame(reservedCtrl);
    CHECK_EQ(parseBytes(reservedCemi).error,
             knxfw::ErrorCode::ReservedFieldViolation);

    // 7) Well-formed chain with a zero-length TLV and a normal TLV parses.
    CemiSpec good;
    good.additionalInfo.push_back(makeTlv(0x01, {}));
    good.additionalInfo.push_back(makeTlv(0x07, {0x01, 0x02, 0x03}));
    const knxfw::ByteVector goodCemi = buildCemiFrame(good);
    const knxfw::CemiParseResult goodResult = parseBytes(goodCemi);
    CHECK_EQ(goodResult.error, knxfw::ErrorCode::Ok);
    CHECK_EQ(goodResult.frame.additionalInfo.size(), 2u);
    CHECK(goodResult.frame.additionalInfo[0].data.empty());
    CHECK_EQ(goodResult.frame.additionalInfo[1].data.size(), 3u);
}

KNX_TEST(test_truncated_tlv_blocked_inside_secured_tunnel) {
    // The malformed cEMI is wrapped in a fully valid Secure Wrapper: CCM and
    // replay both pass; the firewall must still reject at the cEMI TLV stage.
    const knxfw::ByteVector malformedCemi = {
        0x11, 0x05,
        0x02, 0x05, 0x00, 0x00, 0x00,
        0xBC, 0xE0, 0x11, 0x01, 0x09, 0x01, 0x02, 0x00, 0x81};

    knxfw::KnxFirewall firewall(makeCcmCallback(kTestSessionKey), 16);
    const knxfw::ByteVector frame = buildSecureWrapperFrame(
        WrapperSpec{0x0001, 7001, kLightingGatewaySerial, 0x0001,
                    kTestSessionKey, malformedCemi});

    const knxfw::InspectionReport report =
        firewall.inspect(knxfw::ByteView(frame));
    CHECK_EQ(report.error,
             knxfw::ErrorCode::CemiAdditionalInfoTruncated);
    CHECK(report.wrapper.header.serviceType ==
          knxfw::kServiceTypeSecureWrapper);
    CHECK_EQ(report.wrapper.fields.sequence, 7001ULL);
    CHECK(report.plaintext == malformedCemi);
    CHECK(!report.policyEvaluated);  // cEMI failed before the policy stage
}
