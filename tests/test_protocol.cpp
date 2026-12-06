#include "test_helpers.hpp"

using namespace s2;
using namespace s2_test;
using UnicastDiagnostics = S2Endpoint::UnicastDiagnostics;

void test_aad_binds_all_authenticated_fields() {
    ByteVector extension_a = s2_test::fromHex("040100112233445566778899aabbccddeeff");
    ByteVector extension_b = s2_test::fromHex("040100112233445566778899aabbccddee00");

    S2AadInput base{
        0x01, 0x02, 0x12345678U, 128, 0x55, securityKeyMask(SecurityLevel::AccessControl),
        FrameKind::Unicast, ByteSpan(extension_a)};
    ByteVector base_aad = encodeS2Aad(base);
    S2_CHECK(!base_aad.empty());

    S2AadInput changed_sender = base;
    changed_sender.sender_node_id = 0x03;
    S2_CHECK(encodeS2Aad(changed_sender) != base_aad);

    S2AadInput changed_receiver = base;
    changed_receiver.receiver_node_id = 0x04;
    S2_CHECK(encodeS2Aad(changed_receiver) != base_aad);

    S2AadInput changed_home = base;
    changed_home.home_id = 0x87654321U;
    S2_CHECK(encodeS2Aad(changed_home) != base_aad);

    S2AadInput changed_length = base;
    changed_length.message_length = 129;
    S2_CHECK(encodeS2Aad(changed_length) != base_aad);

    S2AadInput changed_sequence = base;
    changed_sequence.sequence_number = 0x56;
    S2_CHECK(encodeS2Aad(changed_sequence) != base_aad);

    S2AadInput changed_key_bits = base;
    changed_key_bits.key_bits = securityKeyMask(SecurityLevel::Authenticated);
    S2_CHECK(encodeS2Aad(changed_key_bits) != base_aad);

    S2AadInput changed_kind = base;
    changed_kind.kind = FrameKind::Multicast;
    S2_CHECK(encodeS2Aad(changed_kind) != base_aad);

    S2AadInput changed_extension = base;
    changed_extension.extension_bytes = ByteSpan(extension_b);
    S2_CHECK(encodeS2Aad(changed_extension) != base_aad);
}

void test_unicast_roundtrip_and_span_state_machine() {
    UnicastPair pair = UnicastPair::create();
    S2_CHECK_EQ(pair.sender->unicastSpanState(1, 2), SpanState::SpanEstablished);
    S2_CHECK_EQ(pair.receiver->unicastSpanState(1, 2), SpanState::SpanEstablished);

    ByteVector payload = s2_test::asBytes("unicast-s2-payload");
    ByteVector wire;
    std::uint8_t used_sequence = 0xFF;
    S2_CHECK_STATUS(pair.sender->sealUnicast(pair.receiver_node, pair.level, ByteSpan(payload),
                                              wire, &used_sequence),
                    S2Status::Ok);
    S2_CHECK_EQ(used_sequence, static_cast<std::uint8_t>(0));
    S2_CHECK(!wire.empty());

    ParsedS2Frame parsed;
    S2_CHECK_STATUS(parseS2Frame(ByteSpan(wire), parsed), S2Status::Ok);
    S2_CHECK_EQ(parsed.header.home_id, pair.home_id);
    S2_CHECK_EQ(parsed.header.source_node, pair.sender_node);
    S2_CHECK_EQ(parsed.header.destination_node, pair.receiver_node);
    S2_CHECK_EQ(parsed.header.sequence, static_cast<std::uint8_t>(0));
    S2_CHECK_EQ(parsed.extension.key_bits, securityKeyMask(SecurityLevel::AccessControl));

    ByteVector plaintext;
    S2FrameInfo info{};
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(wire), plaintext, &info), S2Status::Ok);
    S2_CHECK(plaintext == payload);
    S2_CHECK_EQ(info.level, SecurityLevel::AccessControl);
    S2_CHECK_EQ(info.sequence, static_cast<std::uint8_t>(0));

    S2Endpoint endpoint(S2EndpointConfig{0x01020304U, 0x01, SecurityLevel::Unauthenticated, 32});
    SpanEntropy span = s2_test::testSpan(0x71);
    S2_CHECK_EQ(endpoint.unicastSpanState(1, 2), SpanState::NoSpan);
    S2_CHECK_STATUS(endpoint.completeUnicastSpan(1, 2, span, SecurityLevel::Authenticated),
                    S2Status::UnknownSession);
    S2_CHECK_STATUS(endpoint.startUnicastSpan(1, 2), S2Status::Ok);
    S2_CHECK_EQ(endpoint.unicastSpanState(1, 2), SpanState::WaitNonceReport);
    S2_CHECK_STATUS(endpoint.startUnicastSpan(1, 2), S2Status::Ok);
    S2_CHECK_STATUS(endpoint.completeUnicastSpan(1, 2, span, SecurityLevel::Authenticated),
                    S2Status::Ok);
    S2_CHECK_EQ(endpoint.unicastSpanState(1, 2), SpanState::SpanEstablished);
    S2_CHECK_STATUS(endpoint.completeUnicastSpan(1, 2, span, SecurityLevel::Authenticated),
                    S2Status::SpanStateInvalid);
    S2_CHECK_STATUS(endpoint.startUnicastSpan(1, 2), S2Status::SpanStateInvalid);
}

void test_monotonic_security_level_and_downgrade() {
    UnicastPair pair =
        UnicastPair::create(SecurityLevel::Authenticated, SecurityLevel::Unauthenticated);
    ByteVector auth_payload = s2_test::asBytes("authenticated-frame");
    ByteVector auth_wire;
    S2_CHECK_STATUS(pair.sender->sealUnicast(2, SecurityLevel::Authenticated,
                                              ByteSpan(auth_payload), auth_wire),
                    S2Status::Ok);
    ByteVector plaintext;
    S2FrameInfo info{};
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(auth_wire), plaintext, &info),
                    S2Status::Ok);
    S2_CHECK_EQ(info.level, SecurityLevel::Authenticated);

    ByteVector access_payload = s2_test::asBytes("access-upgrade-frame");
    ByteVector access_wire;
    S2_CHECK_STATUS(pair.sender->sealUnicast(2, SecurityLevel::AccessControl,
                                              ByteSpan(access_payload), access_wire),
                    S2Status::Ok);
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(access_wire), plaintext, &info),
                    S2Status::Ok);
    S2_CHECK_EQ(info.level, SecurityLevel::AccessControl);

    UnicastDiagnostics diagnostics{};
    S2_CHECK(pair.receiver->unicastDiagnostics(1, 2, diagnostics));
    S2_CHECK_EQ(diagnostics.high_water, SecurityLevel::AccessControl);
    S2_CHECK_EQ(diagnostics.rx_newest, static_cast<std::uint8_t>(1));

    ByteVector downgrade_payload = s2_test::asBytes("downgrade-attempt");
    ByteVector downgrade_wire;
    S2_CHECK_STATUS(pair.sender->sealUnicast(2, SecurityLevel::Authenticated,
                                              ByteSpan(downgrade_payload), downgrade_wire),
                    S2Status::Ok);
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(downgrade_wire), plaintext),
                    S2Status::LevelDowngrade);
    S2_CHECK(pair.receiver->unicastDiagnostics(1, 2, diagnostics));
    S2_CHECK_EQ(diagnostics.high_water, SecurityLevel::AccessControl);
    S2_CHECK_EQ(diagnostics.rx_newest, static_cast<std::uint8_t>(1));

    UnicastPair policy_pair =
        UnicastPair::create(SecurityLevel::Authenticated, SecurityLevel::AccessControl);
    ByteVector policy_wire;
    S2_CHECK_STATUS(policy_pair.sender->sealUnicast(2, SecurityLevel::Authenticated,
                                                    ByteSpan(auth_payload), policy_wire),
                    S2Status::Ok);
    S2_CHECK_STATUS(policy_pair.receiver->openFrame(ByteSpan(policy_wire), plaintext),
                    S2Status::LevelDowngrade);
}

void test_all_three_levels_monotonic_upgrade() {
    UnicastPair pair = UnicastPair::create(SecurityLevel::Unauthenticated);
    const SecurityLevel levels[3] = {
        SecurityLevel::Unauthenticated, SecurityLevel::Authenticated,
        SecurityLevel::AccessControl};

    for (int index = 0; index < 3; ++index) {
        ByteVector payload = s2_test::asBytes("level-upgrade-" + std::to_string(index));
        ByteVector wire;
        S2_CHECK_STATUS(pair.sender->sealUnicast(2, levels[index], ByteSpan(payload), wire),
                        S2Status::Ok);
        ByteVector plaintext;
        S2FrameInfo info{};
        S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(wire), plaintext, &info),
                        S2Status::Ok);
        S2_CHECK(plaintext == payload);
        S2_CHECK_EQ(info.level, levels[index]);
    }

    ByteVector downgrade_payload = s2_test::asBytes("unauthenticated-after-access");
    ByteVector downgrade_wire;
    S2_CHECK_STATUS(pair.sender->sealUnicast(2, SecurityLevel::Unauthenticated,
                                              ByteSpan(downgrade_payload), downgrade_wire),
                    S2Status::Ok);
    ByteVector plaintext;
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(downgrade_wire), plaintext),
                    S2Status::LevelDowngrade);

    SecurityLevel mapped = SecurityLevel::AccessControl;
    S2_CHECK_STATUS(securityLevelFromKeyMask(securityKeyMask(SecurityLevel::Unauthenticated),
                                             &mapped),
                    S2Status::Ok);
    S2_CHECK_EQ(mapped, SecurityLevel::Unauthenticated);
    S2_CHECK_STATUS(securityLevelFromKeyMask(securityKeyMask(SecurityLevel::Authenticated),
                                             &mapped),
                    S2Status::Ok);
    S2_CHECK_EQ(mapped, SecurityLevel::Authenticated);
    S2_CHECK_STATUS(securityLevelFromKeyMask(securityKeyMask(SecurityLevel::AccessControl),
                                             &mapped),
                    S2Status::Ok);
    S2_CHECK_EQ(mapped, SecurityLevel::AccessControl);
    S2_CHECK_STATUS(securityLevelFromKeyMask(0x08, &mapped), S2Status::InvalidArgument);
}

void test_cross_home_and_node_reflection() {
    S2Endpoint source(S2EndpointConfig{0x11111111U, 0x01, SecurityLevel::Unauthenticated, 32});
    s2_test::installAllKeys(source);
    SpanEntropy span = s2_test::testSpan(0x91);
    S2_CHECK_STATUS(source.installUnicastSpan(1, 2, span, SecurityLevel::AccessControl),
                    S2Status::Ok);

    ByteVector payload = s2_test::asBytes("cross-home-reflection");
    ByteVector wire;
    S2_CHECK_STATUS(source.sealUnicast(2, SecurityLevel::AccessControl, ByteSpan(payload), wire),
                    S2Status::Ok);

    S2Endpoint foreign_home(S2EndpointConfig{0x22222222U, 0x02,
                                              SecurityLevel::Unauthenticated, 32});
    s2_test::installAllKeys(foreign_home);
    ByteVector plaintext;
    S2_CHECK_STATUS(foreign_home.openFrame(ByteSpan(wire), plaintext),
                    S2Status::HomeIdMismatch);
    UnicastDiagnostics diagnostics{};
    S2_CHECK(!foreign_home.unicastDiagnostics(1, 2, diagnostics));

    S2Endpoint wrong_node(S2EndpointConfig{0x11111111U, 0x03,
                                           SecurityLevel::Unauthenticated, 32});
    s2_test::installAllKeys(wrong_node);
    S2_CHECK_STATUS(wrong_node.openFrame(ByteSpan(wire), plaintext), S2Status::NodeMismatch);
}

void test_unknown_critical_extension_smuggling() {
    UnicastPair pair = UnicastPair::create();
    S2Extension extension;
    extension.key_bits = securityKeyMask(SecurityLevel::AccessControl);
    ExtensionTlv critical_unknown;
    critical_unknown.type = 0x0F;
    critical_unknown.critical = true;
    critical_unknown.value = {0xAA, 0xBB};
    extension.unknown.push_back(critical_unknown);

    ByteVector extension_bytes;
    S2_CHECK_STATUS(encodeS2Extension(extension, extension_bytes), S2Status::Ok);
    ByteVector fake_ciphertext = s2_test::asBytes("not-a-real-ccm-body");
    CcmTag zero_tag{};
    S2FrameHeader header;
    header.kind = FrameKind::Unicast;
    header.home_id = pair.home_id;
    header.source_node = pair.sender_node;
    header.destination_node = pair.receiver_node;
    header.sequence = 0;
    header.message_length = static_cast<std::uint16_t>(fake_ciphertext.size());

    ByteVector smuggled_wire;
    S2_CHECK_STATUS(encodeS2Frame(header, ByteSpan(extension_bytes),
                                  ByteSpan(fake_ciphertext), zero_tag, smuggled_wire),
                    S2Status::Ok);
    ByteVector plaintext;
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(smuggled_wire), plaintext),
                    S2Status::UnknownCriticalExtension);

    ByteSpan encoded_span(extension_bytes);
    S2Extension decoded;
    S2_CHECK_STATUS(decodeS2Extension(encoded_span, decoded),
                    S2Status::UnknownCriticalExtension);

    S2Extension noncritical_extension;
    noncritical_extension.key_bits = extension.key_bits;
    ExtensionTlv unknown_optional;
    unknown_optional.type = 0x0E;
    unknown_optional.critical = false;
    unknown_optional.value = {0x01};
    noncritical_extension.unknown.push_back(unknown_optional);
    ByteVector optional_bytes;
    S2_CHECK_STATUS(encodeS2Extension(noncritical_extension, optional_bytes), S2Status::Ok);
    S2_CHECK_STATUS(decodeS2Extension(ByteSpan(optional_bytes), decoded), S2Status::Ok);
    S2_CHECK_EQ(decoded.unknown.size(), static_cast<std::size_t>(1));
    S2_CHECK(!decoded.unknown[0].critical);
}

void test_ccm_failure_atomic_rollback_and_retry() {
    UnicastPair pair = UnicastPair::create();
    ByteVector payload = s2_test::asBytes("atomic-rollback-frame");
    ByteVector wire;
    S2_CHECK_STATUS(pair.sender->sealUnicast(2, SecurityLevel::AccessControl,
                                              ByteSpan(payload), wire),
                    S2Status::Ok);

    ByteVector bad_wire = s2_test::flipLastCiphertextByte(wire);
    ByteVector plaintext;
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(bad_wire), plaintext),
                    S2Status::AuthenticationFailed);

    UnicastDiagnostics diagnostics{};
    S2_CHECK(pair.receiver->unicastDiagnostics(1, 2, diagnostics));
    S2_CHECK_EQ(diagnostics.rx_newest, static_cast<std::uint8_t>(0));
    S2_CHECK_EQ(diagnostics.rx_bitmap, 0U);
    S2_CHECK(diagnostics.drbg_ready);

    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(wire), plaintext), S2Status::Ok);
    S2_CHECK(plaintext == payload);

    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(wire), plaintext),
                    S2Status::ReplayWindow);

    ByteVector second_payload = s2_test::asBytes("after-rollback-next-frame");
    ByteVector second_wire;
    S2_CHECK_STATUS(pair.sender->sealUnicast(2, SecurityLevel::AccessControl,
                                             ByteSpan(second_payload), second_wire),
                    S2Status::Ok);
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(second_wire), plaintext),
                    S2Status::Ok);
    S2_CHECK(plaintext == second_payload);
}

void test_wire_field_tampering_is_detected() {
    UnicastPair pair = UnicastPair::create();
    ByteVector payload = s2_test::asBytes("tamper-each-field");
    ByteVector wire;
    S2_CHECK_STATUS(pair.sender->sealUnicast(2, SecurityLevel::AccessControl,
                                              ByteSpan(payload), wire),
                    S2Status::Ok);
    ByteVector plaintext;

    ByteVector home_wire = wire;
    home_wire[4] ^= 0x01U;
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(home_wire), plaintext),
                    S2Status::HomeIdMismatch);

    ByteVector destination_wire = wire;
    destination_wire[9] = 0x03;
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(destination_wire), plaintext),
                    S2Status::NodeMismatch);

    ByteVector key_wire = wire;
    key_wire[14] ^= 0x01U;
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(key_wire), plaintext),
                    S2Status::MalformedExtension);

    ByteVector length_wire = wire;
    length_wire[13] ^= 0x01U;
    S2_CHECK(pair.receiver->openFrame(ByteSpan(length_wire), plaintext) != S2Status::Ok);

    ByteVector version_wire = wire;
    version_wire[2] = 2;
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(version_wire), plaintext),
                    S2Status::UnsupportedVersion);

    ByteVector magic_wire = wire;
    magic_wire[0] ^= 0xFFU;
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(magic_wire), plaintext),
                    S2Status::MalformedFrame);

    ByteVector sequence_wire = wire;
    sequence_wire[10] = 0xFF;
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(sequence_wire), plaintext),
                    S2Status::AuthenticationFailed);

    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(wire), plaintext), S2Status::Ok);
    S2_CHECK(plaintext == payload);
}

int main() {
    S2_RUN_TEST(test_aad_binds_all_authenticated_fields);
    S2_RUN_TEST(test_unicast_roundtrip_and_span_state_machine);
    S2_RUN_TEST(test_monotonic_security_level_and_downgrade);
    S2_RUN_TEST(test_all_three_levels_monotonic_upgrade);
    S2_RUN_TEST(test_cross_home_and_node_reflection);
    S2_RUN_TEST(test_unknown_critical_extension_smuggling);
    S2_RUN_TEST(test_ccm_failure_atomic_rollback_and_retry);
    S2_RUN_TEST(test_wire_field_tampering_is_detected);
    std::cout << "checks=" << s2_test::checkCount()
              << " failures=" << s2_test::failureCount() << '\n';
    return s2_test::failureCount() == 0 ? 0 : 1;
}
