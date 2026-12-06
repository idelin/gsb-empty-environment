#include "test_support.hpp"

#include "p25_security/security_context.hpp"

namespace p25test {

using namespace p25sec;

void run_integration_tests() {
    const p25sec::Aes256Key voice_key = key256_hex(
        "101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f");
    const p25sec::Aes128Key lla_key = key128_hex("ffeeddccbbaa99887766554433221100");
    const p25sec::PrincipalKey principal{0x000123, 0x0ABC};

    p25sec::P25SecurityContext context(voice_key);
    context.provision_lla_key(principal, lla_key);

    p25sec::CryptoDescriptor hdu;
    hdu.nac = principal.nac;
    hdu.algid = p25sec::kAlgidAes256;
    hdu.kid = 0x0007;
    hdu.mi = mi_hex("A0B1C2D3E4F5061728");

    P25_CHECK_EQ(context.start_hdu_session(principal, hdu), p25sec::Error::Ok);

    const p25sec::Bytes hdu_wire = p25sec::encode_task_packed_sync(hdu);
    const p25sec::ParseResult parsed_hdu = p25sec::parse_hdu_sync(hdu_wire);
    P25_CHECK(parsed_hdu.valid);
    P25_CHECK_EQ(context.start_hdu_session(principal, parsed_hdu.descriptor),
                 p25sec::Error::Ok);

    const p25sec::Bytes ldu2_wire = p25sec::encode_ess_octets(hdu);
    const p25sec::ParseResult parsed_ldu2 = p25sec::parse_ldu2_es(ldu2_wire, hdu.nac);
    P25_CHECK(parsed_ldu2.valid);
    p25sec::SyncReport first_ldu2 = context.ingest_sync_frame(principal, parsed_ldu2.descriptor);
    P25_CHECK(first_ldu2.outcome == p25sec::SyncOutcome::CurrentEpoch);
    P25_CHECK_EQ(first_ldu2.error, p25sec::Error::Ok);

    const p25sec::Bytes voice_payload = p25sec::hex_decode(
        "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e");
    const p25sec::Bytes ciphertext = context.encrypt_current_superframe(principal, voice_payload);
    P25_CHECK(ciphertext != voice_payload);
    const p25sec::Bytes recovered = context.decrypt_current_superframe(principal, ciphertext);
    P25_CHECK(recovered == voice_payload);

    p25sec::MiSyncTracker* tracker = context.sync_tracker(principal);
    P25_CHECK(tracker != nullptr);
    const p25sec::Mi expected_next_mi = p25sec::roll_mi(hdu.mi, 1);
    p25sec::CryptoDescriptor next_ldu2 = hdu;
    next_ldu2.mi = expected_next_mi;
    const p25sec::SyncReport next_report = context.ingest_sync_frame(principal, next_ldu2);
    P25_CHECK(next_report.outcome == p25sec::SyncOutcome::Advanced);
    P25_CHECK_EQ(next_report.superframe_index, 1U);
    P25_CHECK(tracker->expected_mi() == expected_next_mi);

    const p25sec::Bytes next_cipher = context.encrypt_current_superframe(principal, voice_payload);
    P25_CHECK(next_cipher != ciphertext);
    P25_CHECK(context.decrypt_current_superframe(principal, next_cipher) == voice_payload);

    p25sec::SyncReport replay_hdu = context.ingest_sync_frame(principal, hdu);
    P25_CHECK(replay_hdu.outcome == p25sec::SyncOutcome::Rejected);
    P25_CHECK_EQ(replay_hdu.error, p25sec::Error::MiReplay);

    p25sec::CryptoDescriptor tampered = next_ldu2;
    tampered.mi[0] = static_cast<p25sec::Byte>(tampered.mi[0] ^ 0x01U);
    p25sec::SyncReport tamper_report = context.ingest_sync_frame(principal, tampered);
    P25_CHECK(tamper_report.outcome == p25sec::SyncOutcome::Rejected);
    P25_CHECK_EQ(tamper_report.error, p25sec::Error::SyncDesynchronization);

    p25sec::CryptoDescriptor wrong_nac = next_ldu2;
    wrong_nac.nac = 0x0456;
    p25sec::SyncReport nac_report = context.ingest_sync_frame(principal, wrong_nac);
    P25_CHECK_EQ(nac_report.error, p25sec::Error::NacMismatch);

    p25sec::CryptoDescriptor downgrade = next_ldu2;
    downgrade.algid = p25sec::kAlgidClear;
    downgrade.mi = Mi{};
    p25sec::SyncReport downgrade_report = context.ingest_sync_frame(principal, downgrade);
    P25_CHECK_EQ(downgrade_report.error, p25sec::Error::PlaintextDowngrade);

    const p25sec::PrincipalKey other_nac{principal.unit_id, 0x0456};
    context.provision_lla_key(other_nac, lla_key);
    p25sec::CryptoDescriptor other_hdu = hdu;
    other_hdu.nac = other_nac.nac;
    P25_CHECK_EQ(context.start_hdu_session(other_nac, other_hdu), p25sec::Error::Ok);
    P25_CHECK(context.ingest_sync_frame(other_nac, other_hdu).outcome ==
             p25sec::SyncOutcome::CurrentEpoch);

    const Rs rs = rs_hex("1234567890abcdef1234");
    P25_CHECK_EQ(context.lla().issue_challenge(principal, rs), p25sec::Error::Ok);
    const std::uint32_t res1 = p25sec::compute_res1(lla_key, principal.unit_id,
                                                    principal.nac, rs);
    p25sec::LlaVerification auth = context.lla().verify_response(principal, rs, res1);
    P25_CHECK(auth.accepted);

    p25sec::LlaVerification replay_auth = context.lla().verify_response(principal, rs, res1);
    P25_CHECK(!replay_auth.accepted);
    P25_CHECK_EQ(replay_auth.error, p25sec::Error::ChallengeReplay);

    const Rs cross_rs = rs_hex("fedcba9876543210fedc");
    P25_CHECK_EQ(context.lla().issue_challenge(other_nac, cross_rs), p25sec::Error::Ok);
    const std::uint32_t wrong_context_res1 = p25sec::compute_res1(
        lla_key, principal.unit_id, principal.nac, cross_rs);
    p25sec::LlaVerification cross_auth = context.lla().verify_response(
        other_nac, cross_rs, wrong_context_res1);
    P25_CHECK(!cross_auth.accepted);
    P25_CHECK_EQ(cross_auth.error, p25sec::Error::BadResponse);
}

} // namespace p25test
