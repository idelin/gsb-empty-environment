#include "test_framework.hpp"
#include "test_helpers.hpp"
#include "handshake_fixture.hpp"

using namespace hdcp23;
using namespace hdcp23_test;

HDCP_TEST(full_ake_lc_ske_handshake_exports_matching_keys) {
    HandshakeHarness harness;
    harness.run_happy_path(1005);

    CHECK_EQ(harness.engine.state(), HandshakeState::Authenticated);
    CHECK_EQ(harness.engine.phase(), HandshakePhase::Authenticated);

    SessionKeys exported;
    CHECK_STATUS(harness.engine.export_session_keys(exported));
    CHECK_EQ(exported.ks, harness.session_keys.ks);
    CHECK_EQ(exported.r_iv, harness.session_keys.r_iv);
    CHECK_EQ(harness.peer_decrypt_ks(), harness.session_keys.ks);

    const ByteVector ske_wire = harness.ske.encode();
    CHECK_EQ(ske_wire.size(), 24U);
    CHECK_EQ(SkeSendEks::decode(ske_wire).e_ks, harness.ske.e_ks);
    CHECK_EQ(SkeSendEks::decode(ske_wire).r_iv, harness.ske.r_iv);

    const ByteVector h_wire = AkeSendHPrime{harness.kd_material.kd}.encode();
    CHECK_EQ(h_wire.size(), 32U);
}

HDCP_TEST(state_machine_strictly_enforces_ake_lc_ske_order) {
    HandshakeHarness harness;

    AkeSendHPrime h_prime{};
    CHECK_EQ(harness.engine.process_h_prime(h_prime).code, ErrorCode::InvalidState);

    LcInit lc_init{};
    CHECK_EQ(harness.engine.start_lc(lc_init).code, ErrorCode::InvalidState);

    SkeSendEks ske{};
    CHECK_EQ(harness.engine.build_ske(ske).code, ErrorCode::InvalidState);

    SessionKeys keys{};
    CHECK_EQ(harness.engine.export_session_keys(keys).code, ErrorCode::MissingSessionKeys);

    harness.start_ake();
    CHECK_EQ(harness.engine.start_lc(lc_init).code, ErrorCode::InvalidState);

    harness.send_cert();
    harness.send_h_using_stored_caps();
    harness.start_lc(1000);
    harness.send_valid_l(1001);
    harness.send_ske_and_complete();

    CHECK_EQ(harness.engine.state(), HandshakeState::Authenticated);
    CHECK_EQ(harness.engine.start_ake(harness.init).code, ErrorCode::InvalidState);
    CHECK_EQ(harness.engine.process_l_prime(harness.make_valid_l_prime(), 1002).code,
             ErrorCode::InvalidState);

    harness.engine.reset();
    CHECK_EQ(harness.engine.state(), HandshakeState::Idle);
    CHECK_EQ(harness.engine.export_session_keys(keys).code, ErrorCode::MissingSessionKeys);
}

HDCP_TEST(tampered_tx_caps_is_detected_by_constant_time_h_prime_check) {
    HandshakeHarness harness;
    harness.start_ake();

    // Attacker modifies TxCaps after the transmitter's state was initialized,
    // so the receiver computes H' over the downgraded wire capability.
    harness.init.tx_caps[2] ^= 0x80;
    harness.send_cert();

    AkeSendHPrime message;
    message.h_prime = harness.expected_h_prime(harness.init.tx_caps);
    const Status status = harness.engine.process_h_prime(message);

    CHECK_EQ(status.code, ErrorCode::HPrimeMismatch);
    CHECK_EQ(harness.engine.state(), HandshakeState::Failed);

    SessionKeys keys{};
    CHECK_EQ(harness.engine.export_session_keys(keys).code, ErrorCode::MissingSessionKeys);
}

HDCP_TEST(tampered_rx_caps_is_detected_by_h_prime_binding) {
    HandshakeHarness harness;
    harness.start_ake();

    Capabilities downgraded_rx_caps = harness.receiver_caps;
    downgraded_rx_caps[0] = 0x01;  // Claim an older HDCP protocol version.
    harness.send_cert(good_receiver_id(), downgraded_rx_caps);

    AkeSendHPrime message;
    message.h_prime = harness.expected_h_prime(harness.receiver_caps);
    const Status status = harness.engine.process_h_prime(message);

    CHECK_EQ(status.code, ErrorCode::HPrimeMismatch);
    CHECK_EQ(harness.engine.state(), HandshakeState::Failed);
    CHECK_EQ(harness.engine.circuit_breaker().failure_count(), 0U);
}

HDCP_TEST(lc_accepts_response_at_exact_20ms_boundary) {
    HandshakeHarness harness;
    harness.start_ake();
    harness.send_cert();
    harness.send_h_using_stored_caps();
    harness.start_lc(0);

    const LcSendLPrime l_prime = harness.make_valid_l_prime();
    CHECK_STATUS(harness.engine.process_l_prime(l_prime, 20));
    CHECK_EQ(harness.engine.state(), HandshakeState::LcVerified);

    harness.send_ske_and_complete();
    CHECK_EQ(harness.engine.state(), HandshakeState::Authenticated);
    CHECK_EQ(harness.peer_decrypt_ks(), harness.session_keys.ks);
}

HDCP_TEST(lc_timeout_aborts_and_wipes_session_export) {
    HandshakeHarness harness;
    harness.start_ake();
    harness.send_cert();
    harness.send_h_using_stored_caps();
    harness.start_lc(0);

    const LcSendLPrime late_l_prime = harness.make_valid_l_prime();
    const Status status = harness.engine.process_l_prime(late_l_prime, 21);

    CHECK_EQ(status.code, ErrorCode::LcTimeout);
    CHECK_EQ(harness.engine.state(), HandshakeState::Failed);
    CHECK_EQ(harness.engine.circuit_breaker().failure_count(), 1U);
    CHECK(!harness.engine.circuit_breaker().open());

    SessionKeys keys{};
    CHECK_EQ(harness.engine.export_session_keys(keys).code, ErrorCode::MissingSessionKeys);

    harness.engine.reset();
    CHECK_EQ(harness.engine.state(), HandshakeState::Idle);
    CHECK_EQ(harness.engine.circuit_breaker().failure_count(), 1U);
}

HDCP_TEST(lc_mismatch_uses_constant_time_comparison_and_counts_failures) {
    HandshakeHarness harness;
    harness.start_ake();
    harness.send_cert();
    harness.send_h_using_stored_caps();
    harness.start_lc(1000);

    LcSendLPrime wrong{};
    wrong.l_prime[0] ^= 0x01;
    const Status status = harness.engine.process_l_prime(wrong, 1004);

    CHECK_EQ(status.code, ErrorCode::LPrimeMismatch);
    CHECK_EQ(harness.engine.state(), HandshakeState::Failed);
    CHECK_EQ(harness.engine.circuit_breaker().failure_count(), 1U);
}

HDCP_TEST(lc_circuit_breaker_trips_after_1024_cumulative_failures) {
    HandshakeHarness harness;

    for (std::uint32_t failure = 1; failure <= LcCircuitBreaker::kFailureLimit; ++failure) {
        harness.engine.reset();
        harness.start_ake();
        harness.send_cert();
        harness.send_h_using_stored_caps();
        harness.start_lc(0);

        LcSendLPrime invalid_l_prime{};
        const Status status = harness.engine.process_l_prime(invalid_l_prime, 1);

        if (failure < LcCircuitBreaker::kFailureLimit) {
            CHECK_EQ(status.code, ErrorCode::LPrimeMismatch);
        } else {
            CHECK_EQ(status.code, ErrorCode::CircuitOpen);
        }
        CHECK_EQ(harness.engine.circuit_breaker().failure_count(), failure);
        CHECK_EQ(harness.engine.state(), HandshakeState::Failed);
    }

    CHECK(harness.engine.circuit_breaker().open());

    harness.engine.reset();
    const Status restart_after_trip = harness.engine.start_ake(harness.init);
    CHECK_EQ(restart_after_trip.code, ErrorCode::CircuitOpen);

    harness.engine.reset_circuit_breaker();
    harness.engine.reset();
    CHECK_STATUS(harness.engine.start_ake(harness.init));
    CHECK_EQ(harness.engine.state(), HandshakeState::AkeInitSent);
}

HDCP_TEST(revoked_receiver_id_is_rejected_before_km_exchange) {
    HandshakeHarness harness;

    const SrmMessage srm = harness.adapter.make_srm(
        1, {SrmVrl{7, {revoked_receiver_id()}}, SrmVrl{8, {good_receiver_id()}}});
    CHECK_STATUS(harness.store.ingest(srm.encode()));

    harness.start_ake();
    harness.cert = AkeSendCert{};
    harness.cert.receiver_id = revoked_receiver_id();
    harness.cert.certificate = harness.adapter.make_certificate(
        revoked_receiver_id(), ByteVector{0x09, 0x08});
    harness.cert.r_rx = harness.receiver_random;
    harness.cert.rx_caps = harness.receiver_caps;

    AkeNoStoredKm outbound{};
    const Status status =
        harness.engine.process_cert_no_stored(harness.cert, harness.km_encryptor(), outbound);

    CHECK_EQ(status.code, ErrorCode::RevokedReceiver);
    CHECK_EQ(harness.engine.state(), HandshakeState::Failed);
    CHECK(outbound.encrypted_km.empty());
    CHECK(harness.store.is_revoked(revoked_receiver_id()));
    CHECK(harness.store.is_revoked(good_receiver_id()));

    SessionKeys keys{};
    CHECK_EQ(harness.engine.export_session_keys(keys).code, ErrorCode::MissingSessionKeys);
}

HDCP_TEST(stored_km_message_path_completes_full_handshake) {
    HandshakeHarness harness;
    harness.start_ake();

    StoredKmRecord record;
    record.receiver_id = good_receiver_id();
    record.km = hex_array<16>("00112233445566778899aabbccddeeff");
    record.e_kh_km = hex_array<16>("000102030405060708090a0b0c0d0e0f");
    record.m = hex_array<16>("f0e0d0c0b0a090807060504030201001");

    harness.cert = AkeSendCert{};
    harness.cert.receiver_id = record.receiver_id;
    harness.cert.certificate = harness.adapter.make_certificate(
        record.receiver_id, ByteVector{0x0a, 0x0b, 0x0c});
    harness.cert.r_rx = harness.receiver_random;
    harness.cert.rx_caps = harness.receiver_caps;

    AkeStoredKm stored_outbound{};
    CHECK_STATUS(harness.engine.process_cert_stored(harness.cert, record, stored_outbound));
    CHECK_EQ(stored_outbound.e_kh_km, record.e_kh_km);
    CHECK_EQ(stored_outbound.m, record.m);

    harness.km = record.km;
    harness.kd_material = derive_kd(
        harness.km, random64_from_u64(harness.init.r_tx),
        random64_from_u64(harness.cert.r_rx));

    harness.send_h_using_stored_caps();
    harness.start_lc(1000);
    harness.send_valid_l(1004);
    harness.send_ske_and_complete();

    CHECK_EQ(harness.engine.state(), HandshakeState::Authenticated);
    CHECK_EQ(harness.peer_decrypt_ks(), harness.session_keys.ks);
}

HDCP_TEST(raw_wire_entry_points_run_complete_flow) {
    HandshakeHarness harness;
    AkeInit init_out{};
    CHECK_STATUS(harness.engine.start_ake(init_out));
    harness.init = init_out;

    harness.cert = AkeSendCert{};
    harness.cert.receiver_id = good_receiver_id();
    harness.cert.certificate = harness.adapter.make_certificate(
        good_receiver_id(), ByteVector{0x01, 0x02, 0x03});
    harness.cert.r_rx = harness.receiver_random;
    harness.cert.rx_caps = harness.receiver_caps;
    const ByteVector cert_raw = harness.cert.encode();

    AkeNoStoredKm km_out{};
    CHECK_STATUS(harness.engine.process_raw_cert_no_stored(cert_raw, harness.km_encryptor(),
                                                          km_out));
    harness.km = harness.adapter.unwrap_km(km_out.encrypted_km);
    harness.kd_material = derive_kd(harness.km, random64_from_u64(harness.init.r_tx),
                                   random64_from_u64(harness.cert.r_rx));

    const Hmac256 h_prime = harness.expected_h_prime(harness.cert.rx_caps);
    CHECK_STATUS(harness.engine.process_raw_h_prime(AkeSendHPrime{h_prime}.encode()));

    harness.start_lc(1000);
    const LcSendLPrime l_prime = harness.make_valid_l_prime();
    CHECK_STATUS(harness.engine.process_raw_l_prime(l_prime.encode(), 1006));

    CHECK_STATUS(harness.engine.build_ske(harness.ske));
    CHECK_STATUS(harness.engine.complete_authentication());
    CHECK_STATUS(harness.engine.export_session_keys(harness.session_keys));
    CHECK_EQ(harness.peer_decrypt_ks(), harness.session_keys.ks);
}
