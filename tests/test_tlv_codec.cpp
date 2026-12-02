#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace lldp;
using namespace lldp_test;

TEST_CASE(HeaderPacksSevenBitTypeAndNineBitLength) {
    Bytes out;
    AppendTlvHeader(out, 127, 511);
    CHECK_EQ(out.size(), 2u);
    CHECK_EQ(out[0], 0xFF);
    CHECK_EQ(out[1], 0xFF);

    out.clear();
    AppendTlvHeader(out, 1, 7);
    CHECK_EQ(out[0], 0x02);
    CHECK_EQ(out[1], 0x07);

    out.clear();
    AppendTlvHeader(out, 126, 256);
    CHECK_EQ(out[0], 0xFD);
    CHECK_EQ(out[1], 0x00);

    FrameCursor cursor(out.data(), out.size());
    std::uint8_t type = 0;
    std::uint16_t length = 0;
    CHECK(cursor.readTlvHeader(type, length));
    CHECK_EQ(type, 126);
    CHECK_EQ(length, 256);
}

TEST_CASE(MaxTlvLengthAcceptedAndOverflowRejected) {
    Bytes value(kMaxTlvLength, 0xAB);
    Bytes encoded;
    CHECK(AppendTlv(encoded, 5, value));
    CHECK_EQ(encoded.size(), 2u + kMaxTlvLength);

    FrameCursor cursor(encoded.data(), encoded.size());
    std::uint8_t type = 0;
    std::uint16_t length = 0;
    CHECK(cursor.readTlvHeader(type, length));
    CHECK_EQ(type, 5);
    CHECK_EQ(static_cast<std::size_t>(length), kMaxTlvLength);

    Bytes too_long(kMaxTlvLength + 1, 0x01);
    Bytes rejected;
    CHECK(!AppendTlv(rejected, 5, too_long));
    CHECK(rejected.empty());
}

TEST_CASE(FullFrameRoundTripsEveryTlv) {
    LldpFrame frame = sample_frame();
    frame.has_port_description = true;
    frame.port_description = "uplink port";
    frame.has_system_description = true;
    frame.system_description = "leaf switch v1.0";
    frame.has_system_capabilities = true;
    frame.system_capabilities = SystemCapabilities{0x0014, 0x0004};

    ManagementAddress management;
    management.management_address_subtype = 1;
    management.management_address = {10, 0, 0, 1};
    management.interface_numbering_subtype = 2;
    management.interface_number = 42;
    management.object_identifier_length = 0;
    frame.management_addresses.push_back(management);

    RawTlv reserved;
    reserved.type = 50;
    reserved.value = {0xDE, 0xAD};
    frame.unknown_tlvs.push_back(reserved);

    OrganizationSpecificTlv org;
    org.oui[0] = 0x00;
    org.oui[1] = 0x80;
    org.oui[2] = 0xC2;
    org.subtype = 1;
    org.payload = {0x03, 0xE8};
    frame.organization_specific.push_back(org);

    Bytes wire;
    DecodeResult encoded = EncodeFrame(frame, wire);
    CHECK(encoded);

    LldpFrame decoded;
    DecodeResult result = DecodeFrame(wire, decoded);
    CHECK(result);
    CHECK_EQ(decoded.chassis_id.subtype, frame.chassis_id.subtype);
    CHECK(decoded.chassis_id.value == frame.chassis_id.value);
    CHECK(decoded.port_id.value == frame.port_id.value);
    CHECK_EQ(decoded.ttl_seconds, frame.ttl_seconds);
    CHECK_EQ(decoded.port_description, frame.port_description);
    CHECK_EQ(decoded.system_name, frame.system_name);
    CHECK_EQ(decoded.system_description, frame.system_description);
    CHECK_EQ(decoded.system_capabilities.supported, 0x0014);
    CHECK_EQ(decoded.system_capabilities.enabled, 0x0004);
    CHECK_EQ(decoded.management_addresses.size(), 1u);
    CHECK(decoded.management_addresses[0].management_address ==
          Bytes({10, 0, 0, 1}));
    CHECK_EQ(decoded.management_addresses[0].interface_number, 42u);
    CHECK_EQ(decoded.unknown_tlvs.size(), 1u);
    CHECK_EQ(decoded.unknown_tlvs[0].type, 50);
    CHECK(decoded.unknown_tlvs[0].value == Bytes({0xDE, 0xAD}));
    CHECK_EQ(decoded.organization_specific.size(), 1u);
    CHECK_EQ(decoded.organization_specific[0].oui[2], 0xC2);
    CHECK_EQ(decoded.organization_specific[0].subtype, 1);
    CHECK(decoded.organization_specific[0].payload == Bytes({0x03, 0xE8}));

    Bytes reencoded;
    CHECK(EncodeFrame(decoded, reencoded));
    CHECK(reencoded == wire);
}

TEST_CASE(MandatoryOrderIsEnforced) {
    LldpFrame ignored;

    Bytes empty;
    CHECK_EQ(DecodeFrame(empty, ignored).error,
             DecodeError::kMissingChassisId);

    Bytes starts_with_port;
    put_tlv(starts_with_port, 2, {7, 'p'});
    put_tlv(starts_with_port, 1, {4, 1, 2, 3, 4, 5, 6});
    put_tlv(starts_with_port, 3, {0, 10});
    put_end(starts_with_port);
    CHECK_EQ(DecodeFrame(starts_with_port, ignored).error,
             DecodeError::kMissingChassisId);

    Bytes chassis_only;
    put_tlv(chassis_only, 1, {4, 1, 2, 3, 4, 5, 6});
    put_tlv(chassis_only, 2, {7, 'p'});
    put_tlv(chassis_only, 3, {0, 10});
    CHECK_EQ(DecodeFrame(chassis_only, ignored).error,
             DecodeError::kMissingEndOfLldpdu);

    Bytes no_port;
    put_tlv(no_port, 1, {4, 1, 2, 3, 4, 5, 6});
    put_tlv(no_port, 3, {0, 10});
    put_end(no_port);
    CHECK_EQ(DecodeFrame(no_port, ignored).error,
             DecodeError::kMissingPortId);

    Bytes no_ttl;
    put_tlv(no_ttl, 1, {4, 1, 2, 3, 4, 5, 6});
    put_tlv(no_ttl, 2, {7, 'p'});
    put_tlv(no_ttl, 5, {'x'});
    put_end(no_ttl);
    CHECK_EQ(DecodeFrame(no_ttl, ignored).error, DecodeError::kMissingTtl);
}

TEST_CASE(DuplicateMandatoryTlvsAreRejected) {
    LldpFrame ignored;

    Bytes duplicate_chassis;
    put_tlv(duplicate_chassis, 1, {4, 1, 2, 3, 4, 5, 6});
    put_tlv(duplicate_chassis, 2, {7, 'p'});
    put_tlv(duplicate_chassis, 3, {0, 10});
    put_tlv(duplicate_chassis, 1, {4, 1, 2, 3, 4, 5, 6});
    put_end(duplicate_chassis);
    CHECK_EQ(DecodeFrame(duplicate_chassis, ignored).error,
             DecodeError::kDuplicateChassisId);

    Bytes duplicate_port;
    put_tlv(duplicate_port, 1, {4, 1, 2, 3, 4, 5, 6});
    put_tlv(duplicate_port, 2, {7, 'p'});
    put_tlv(duplicate_port, 3, {0, 10});
    put_tlv(duplicate_port, 2, {7, 'q'});
    put_end(duplicate_port);
    CHECK_EQ(DecodeFrame(duplicate_port, ignored).error,
             DecodeError::kDuplicatePortId);

    Bytes duplicate_ttl;
    put_tlv(duplicate_ttl, 1, {4, 1, 2, 3, 4, 5, 6});
    put_tlv(duplicate_ttl, 2, {7, 'p'});
    put_tlv(duplicate_ttl, 3, {0, 10});
    put_tlv(duplicate_ttl, 3, {0, 20});
    put_end(duplicate_ttl);
    CHECK_EQ(DecodeFrame(duplicate_ttl, ignored).error,
             DecodeError::kDuplicateTtl);

    Bytes duplicate_optional;
    put_tlv(duplicate_optional, 1, {4, 1, 2, 3, 4, 5, 6});
    put_tlv(duplicate_optional, 2, {7, 'p'});
    put_tlv(duplicate_optional, 3, {0, 10});
    put_tlv(duplicate_optional, 5, {'a'});
    put_tlv(duplicate_optional, 5, {'b'});
    put_end(duplicate_optional);
    CHECK_EQ(DecodeFrame(duplicate_optional, ignored).error,
             DecodeError::kDuplicateOptional);
}

TEST_CASE(TruncatedFramesNeverReadOutOfBounds) {
    LldpFrame ignored;

    Bytes one_byte = {0x02};
    CHECK_EQ(DecodeFrame(one_byte, ignored).error,
             DecodeError::kTruncatedHeader);

    Bytes dangling_value;
    AppendTlvHeader(dangling_value, 1, 9);
    dangling_value.push_back(4);
    CHECK_EQ(DecodeFrame(dangling_value, ignored).error,
             DecodeError::kTruncatedValue);

    Bytes cut_inside_value;
    put_tlv(cut_inside_value, 1, {4, 1, 2, 3, 4, 5, 6});
    put_tlv(cut_inside_value, 2, {7, 'p'});
    put_tlv(cut_inside_value, 3, {0, 10});
    AppendTlvHeader(cut_inside_value, 5, 8);
    cut_inside_value.push_back('a');
    cut_inside_value.push_back('b');
    CHECK_EQ(DecodeFrame(cut_inside_value, ignored).error,
             DecodeError::kTruncatedValue);

    Bytes full = valid_frame();
    for (std::size_t cut = 0; cut < full.size(); ++cut) {
        Bytes slice(full.begin(),
                    full.begin() + static_cast<long>(cut));
        DecodeResult result = DecodeFrame(slice, ignored);
        CHECK(!result || result.error == DecodeError::kNone);
    }
}

TEST_CASE(MalformedFieldValuesAreRejected) {
    LldpFrame ignored;

    Bytes empty_chassis;
    put_tlv(empty_chassis, 1, {7});
    put_tlv(empty_chassis, 2, {7, 'p'});
    put_tlv(empty_chassis, 3, {0, 10});
    put_end(empty_chassis);
    CHECK_EQ(DecodeFrame(empty_chassis, ignored).error,
             DecodeError::kChassisIdMalformed);

    Bytes bad_chassis_subtype;
    put_tlv(bad_chassis_subtype, 1, {8, 'x'});
    put_tlv(bad_chassis_subtype, 2, {7, 'p'});
    put_tlv(bad_chassis_subtype, 3, {0, 10});
    put_end(bad_chassis_subtype);
    CHECK_EQ(DecodeFrame(bad_chassis_subtype, ignored).error,
             DecodeError::kChassisIdMalformed);

    Bytes bad_mac_length;
    put_tlv(bad_mac_length, 1, {4, 1, 2, 3, 4, 5});
    put_tlv(bad_mac_length, 2, {7, 'p'});
    put_tlv(bad_mac_length, 3, {0, 10});
    put_end(bad_mac_length);
    CHECK_EQ(DecodeFrame(bad_mac_length, ignored).error,
             DecodeError::kChassisIdMalformed);

    Bytes bad_port;
    put_tlv(bad_port, 1, {4, 1, 2, 3, 4, 5, 6});
    put_tlv(bad_port, 2, {0, 'p'});
    put_tlv(bad_port, 3, {0, 10});
    put_end(bad_port);
    CHECK_EQ(DecodeFrame(bad_port, ignored).error,
             DecodeError::kPortIdMalformed);

    Bytes bad_ttl;
    put_tlv(bad_ttl, 1, {4, 1, 2, 3, 4, 5, 6});
    put_tlv(bad_ttl, 2, {7, 'p'});
    put_tlv(bad_ttl, 3, {0});
    put_end(bad_ttl);
    CHECK_EQ(DecodeFrame(bad_ttl, ignored).error,
             DecodeError::kTtlMalformed);

    Bytes short_org;
    put_tlv(short_org, 1, {4, 1, 2, 3, 4, 5, 6});
    put_tlv(short_org, 2, {7, 'p'});
    put_tlv(short_org, 3, {0, 10});
    put_tlv(short_org, 127, {0x00, 0x80, 0xC2});
    put_end(short_org);
    CHECK_EQ(DecodeFrame(short_org, ignored).error,
             DecodeError::kOrganizationSpecificMalformed);

    Bytes bad_caps;
    put_tlv(bad_caps, 1, {4, 1, 2, 3, 4, 5, 6});
    put_tlv(bad_caps, 2, {7, 'p'});
    put_tlv(bad_caps, 3, {0, 10});
    put_tlv(bad_caps, 7, {0, 0, 0});
    put_end(bad_caps);
    CHECK_EQ(DecodeFrame(bad_caps, ignored).error,
             DecodeError::kSystemCapabilitiesMalformed);

    Bytes bad_management;
    put_tlv(bad_management, 1, {4, 1, 2, 3, 4, 5, 6});
    put_tlv(bad_management, 2, {7, 'p'});
    put_tlv(bad_management, 3, {0, 10});
    put_tlv(bad_management, 8, {4, 1, 10, 0, 0});
    put_end(bad_management);
    CHECK_EQ(DecodeFrame(bad_management, ignored).error,
             DecodeError::kManagementAddressMalformed);
}

TEST_CASE(EndTlvAndOptionBehavior) {
    LldpFrame ignored;

    Bytes nonzero_end;
    put_tlv(nonzero_end, 1, {4, 1, 2, 3, 4, 5, 6});
    put_tlv(nonzero_end, 2, {7, 'p'});
    put_tlv(nonzero_end, 3, {0, 10});
    AppendTlvHeader(nonzero_end, 0, 1);
    nonzero_end.push_back(0);
    CHECK_EQ(DecodeFrame(nonzero_end, ignored).error,
             DecodeError::kUnexpectedEndOfLldpdu);

    Bytes without_end;
    put_tlv(without_end, 1, {4, 1, 2, 3, 4, 5, 6});
    put_tlv(without_end, 2, {7, 'p'});
    put_tlv(without_end, 3, {0, 10});
    DecodeOptions lenient;
    lenient.require_end_of_lldpdu = false;
    DecodeResult result = DecodeFrame(without_end, ignored, lenient);
    CHECK(result);
}

TEST_CASE(EncodeRejectsMalformedMandatoryFields) {
    LldpFrame frame = sample_frame();
    frame.chassis_id.value.clear();
    Bytes wire;
    DecodeResult result = EncodeFrame(frame, wire);
    CHECK(!result);
    CHECK_EQ(result.error, DecodeError::kChassisIdMalformed);

    frame = sample_frame();
    frame.port_id.subtype = 9;
    result = EncodeFrame(frame, wire);
    CHECK(!result);
    CHECK_EQ(result.error, DecodeError::kPortIdMalformed);
}

TEST_CASE(TtlZeroFrameIsStrictlyValid) {
    Bytes wire = valid_frame(0);
    LldpFrame frame;
    DecodeResult result = DecodeFrame(wire, frame);
    CHECK(result);
    CHECK_EQ(frame.ttl_seconds, 0);
}

RUN_TESTS()
