#include "test_support.hpp"

#include "p25_security/lla.hpp"

namespace p25test {

using namespace p25sec;

void run_lla_tests() {
    const p25sec::PrincipalKey principal{0x123456, 0x123};
    const Aes128Key key = key128_hex("00112233445566778899aabbccddeeff");
    const Rs rs = rs_hex("00112233445566778899");

    const std::uint32_t res1 = p25sec::compute_res1(key, principal.unit_id,
                                                    principal.nac, rs);
    P25_CHECK(res1 != 0);

    p25sec::LlaStateMachine authority;
    authority.provision_key(principal, key);
    P25_CHECK(authority.has_principal(principal));

    P25_CHECK_EQ(authority.issue_challenge(principal, rs), p25sec::Error::Ok);
    p25sec::LlaVerification correct = authority.verify_response(principal, rs, res1);
    P25_CHECK(correct.accepted);
    P25_CHECK_EQ(correct.error, p25sec::Error::Ok);
    P25_CHECK_EQ(authority.consumed_seed_count(principal), 1U);

    p25sec::LlaVerification replay = authority.verify_response(principal, rs, res1);
    P25_CHECK(!replay.accepted);
    P25_CHECK_EQ(replay.error, p25sec::Error::ChallengeReplay);

    const Rs old_rs = rs;
    const Rs new_rs = rs_hex("99887766554433221100");
    P25_CHECK_EQ(authority.issue_challenge(principal, new_rs), p25sec::Error::Ok);
    const std::uint32_t old_res1 = p25sec::compute_res1(key, principal.unit_id,
                                                        principal.nac, old_rs);
    p25sec::LlaVerification old_challenge = authority.verify_response(principal, old_rs, old_res1);
    P25_CHECK(!old_challenge.accepted);
    P25_CHECK_EQ(old_challenge.error, p25sec::Error::ChallengeReplay);

    const std::uint32_t new_res1 = p25sec::compute_res1(key, principal.unit_id,
                                                       principal.nac, new_rs);
    p25sec::LlaVerification wrong = authority.verify_response(principal, new_rs, new_res1 ^ 0x01U);
    P25_CHECK(!wrong.accepted);
    P25_CHECK_EQ(wrong.error, p25sec::Error::BadResponse);

    p25sec::LlaVerification correct_new = authority.verify_response(principal, new_rs, new_res1);
    P25_CHECK(correct_new.accepted);

    const p25sec::PrincipalKey other_nac{principal.unit_id, 0x456};
    authority.provision_key(other_nac, key);
    P25_CHECK_EQ(authority.issue_challenge(other_nac, rs), p25sec::Error::Ok);
    const std::uint32_t cross_nac_res1 = p25sec::compute_res1(key, principal.unit_id,
                                                             other_nac.nac, rs);
    p25sec::LlaVerification cross_nac = authority.verify_response(other_nac, rs, res1);
    P25_CHECK(!cross_nac.accepted);
    P25_CHECK_EQ(cross_nac.error, p25sec::Error::BadResponse);
    p25sec::LlaVerification other_correct = authority.verify_response(other_nac, rs, cross_nac_res1);
    P25_CHECK(other_correct.accepted);

    const p25sec::PrincipalKey unknown{0xABCDEF, 0x123};
    P25_CHECK_EQ(authority.issue_challenge(unknown, rs), p25sec::Error::UnknownPrincipal);
    p25sec::LlaVerification unknown_verify = authority.verify_response(unknown, rs, res1);
    P25_CHECK_EQ(unknown_verify.error, p25sec::Error::UnknownPrincipal);

    bool valid_length = false;
    Rs parsed = p25sec::rs_from_bytes(rs.data(), rs.size(), valid_length);
    P25_CHECK(valid_length);
    P25_CHECK(parsed == rs);
    P25_CHECK(!p25sec::valid_rs_length(rs.data(), 9));
}

} // namespace p25test
