#include "test_crypto.hpp"
#include "test_framework.hpp"

#include <memory>

namespace eapaka_test {

using namespace eapaka;

namespace {

KdfPolicy test_kdf_policy() {
    KdfPolicy policy;
    policy.expected_network_name = "WLAN";
    policy.canonical_bid = {1, 2};
    policy.supported_kdfs = {1, 2};
    policy.required_selected_kdf = 2;
    policy.selection_mode = KdfSelectionMode::HighestNumericVersion;
    policy.enforce_exact_order = true;
    return policy;
}

FixedBytes<16> patterned_rand(Byte seed) {
    FixedBytes<16> value{};
    for (std::size_t i = 0; i < value.size(); ++i) {
        value[i] = static_cast<Byte>(seed + static_cast<Byte>(i));
    }
    return value;
}

FixedBytes<16> rand_from_frame(const ParsedFrame& frame) {
    FixedBytes<16> rand{};
    std::copy(frame.rand()->value.begin(), frame.rand()->value.begin() + kRandLength,
              rand.begin());
    return rand;
}

class Harness {
public:
    Harness(std::size_t max_resyncs = 2, bool auto_resync = false)
        : hmac(test_hmac()),
          gw_config(),
          gw_callbacks(),
          guard_options(),
          random_counter_(0) {
        gw_config.kdf = test_kdf_policy();
        gw_config.sqn_index_bits = kDefaultSqnIndexBits;
        gw_config.sqn_delta = kDefaultSqnDelta;
        gw_config.max_resyncs = max_resyncs;
        gw_config.auto_issue_challenge_after_resync = auto_resync;

        gw_callbacks.hmac = hmac;
        gw_callbacks.milenage = milenage.challenge_callback();
        gw_callbacks.verify_auts = milenage.resync_callback();
        gw_callbacks.random_bytes = [this](FixedBytes<16>& random) -> Status {
            for (Byte& value : random) {
                value = static_cast<Byte>(random_counter_++);
            }
            return Status::success();
        };
        gateway = std::make_unique<GatewayAuthenticator>(gw_config, gw_callbacks);
        gateway->set_identity(identity);

        guard_options.kdf = test_kdf_policy();
        guard_options.identity = identity;
        guard_options.sqn_index_bits = kDefaultSqnIndexBits;
        guard_options.sqn_delta = kDefaultSqnDelta;
        guard_options.max_sync_failures = max_resyncs + 1;
        guard_options.verify_autn_mac = true;
        guard_options.verify_at_mac = true;
        guard = std::make_unique<ChallengeGuard>(
            guard_options, hmac, milenage.ak_callback(), milenage.challenge_callback(),
            milenage.auts_generator_callback());
    }

    Status create_challenge(Byte identifier, std::uint64_t sequence, std::uint8_t index,
                            const FixedBytes<16>& rand, Bytes& challenge) {
        ChallengeCreationRequest request;
        request.rand = rand;
        request.sqn48 = compose_sqn(sequence, index);
        request.amf = 0x8000;
        request.identity = identity;
        return gateway->create_challenge(identifier, request, challenge);
    }

    Bytes build_honest_response(const Bytes& challenge, KeyMaterial* out_keys = nullptr,
                                bool include_kdf_echo = false) {
        ParsedFrame frame;
        if (!decode_frame(ByteView{challenge}, frame).ok()) {
            return {};
        }
        if (frame.rand() == nullptr || frame.autn() == nullptr) {
            return {};
        }

        const FixedBytes<16> rand = rand_from_frame(frame);
        FixedBytes<6> ak{};
        if (!milenage.derive_ak(rand, ak).ok()) {
            return {};
        }

        FixedBytes<6> sqn_xor_ak{};
        FixedBytes<6> sqn_bytes{};
        std::copy(frame.autn()->value.begin(), frame.autn()->value.begin() + 6,
                  sqn_xor_ak.begin());
        for (std::size_t i = 0; i < 6; ++i) {
            sqn_bytes[i] = static_cast<Byte>(sqn_xor_ak[i] ^ ak[i]);
        }
        const SqnComponents sqn = parse_sqn_bytes(ByteView{sqn_bytes});
        const std::uint16_t amf = load_be16(frame.autn()->value.data() + 6);

        MilenageChallengeRequest milenage_request;
        const Bytes identity_bytes = as_bytes(identity);
        milenage_request.identity = ByteView{identity_bytes};
        milenage_request.rand = rand;
        milenage_request.sqn48 = sqn.sqn48;
        milenage_request.amf = amf;

        ChallengeVector vector;
        if (!milenage.challenge(milenage_request, vector).ok()) {
            return {};
        }

        Bytes network_name;
        KdfSelection selection;
        if (!validate_challenge_binding(frame, gw_config.kdf, network_name, selection).ok()) {
            return {};
        }

        DeriveKeysRequest key_request;
        key_request.ck = vector.ck;
        key_request.ik = vector.ik;
        key_request.network_name = ByteView{network_name};
        key_request.sqn_xor_ak = ByteView{sqn_xor_ak};
        key_request.identity = ByteView{identity_bytes};
        key_request.kdf = selection.selected;

        KeyMaterial keys;
        if (!derive_aka_prime_keys(hmac, key_request, keys).ok()) {
            return {};
        }
        if (out_keys != nullptr) {
            *out_keys = keys;
        }

        FrameEncoder encoder(EapCode::Response, frame.identifier, AkaSubtype::Challenge);
        encoder.add_attribute(AttributeType::Res, ByteView{vector.res});
        if (include_kdf_echo) {
            for (std::uint16_t kdf : gw_config.kdf.canonical_bid) {
                encoder.add_kdf(kdf);
            }
        }
        encoder.add_mac_placeholder();
        Bytes response = encoder.finish();
        if (!seal_frame_mac(response, ByteView{keys.k_aut}, hmac).ok()) {
            return {};
        }
        return response;
    }

    DeterministicMilenage milenage;
    HmacSha256Fn hmac;
    std::string identity = "0555444333222111";
    GatewayConfig gw_config;
    GatewayCallbacks gw_callbacks;
    ChallengeGuardOptions guard_options;
    std::unique_ptr<GatewayAuthenticator> gateway;
    std::unique_ptr<ChallengeGuard> guard;

private:
    unsigned random_counter_;
};

Bytes rebuild_challenge_with_kdf_list(const ParsedFrame& original,
                                     const std::vector<std::uint16_t>& kdfs) {
    FrameEncoder encoder(EapCode::Request, original.identifier, AkaSubtype::Challenge);
    encoder.add_attribute(AttributeType::Rand, ByteView{original.rand()->value});
    encoder.add_attribute(AttributeType::Autn, ByteView{original.autn()->value});
    encoder.add_attribute(AttributeType::KdfInput,
                          ByteView{original.kdf_input()->value});
    for (std::uint16_t kdf : kdfs) {
        encoder.add_kdf(kdf);
    }
    encoder.add_mac_placeholder();
    return encoder.finish();
}

}  // namespace

void run_gateway_flow_tests(TestRunner& runner) {
    {
        Harness harness;
        const FixedBytes<16> rand = patterned_rand(0x10);
        Bytes challenge;
        TEST_CHECK_STATUS(runner,
                          harness.create_challenge(1, 1, 0, rand, challenge));
        TEST_CHECK_EQ(runner, harness.gateway->state(), GatewayState::ChallengePending);

        ChallengeVerdict verdict;
        Status guard_status = harness.guard->inspect(ByteView{challenge}, verdict);
        TEST_CHECK_STATUS(runner, guard_status);
        TEST_CHECK(verdict.at_mac_valid);
        TEST_CHECK_EQ(runner, verdict.kdf.selected, static_cast<std::uint16_t>(2));

        KeyMaterial peer_keys;
        Bytes response = harness.build_honest_response(challenge, &peer_keys, true);
        TEST_CHECK(runner, !response.empty());

        GatewayReply reply;
        Status handle_status = harness.gateway->handle_frame(ByteView{response}, reply);
        TEST_CHECK_STATUS(runner, handle_status);
        TEST_CHECK(runner, reply.authentication_succeeded);
        TEST_CHECK_EQ(runner, harness.gateway->state(), GatewayState::Authenticated);
        TEST_CHECK(runner, reply.frame == build_eap_success(1));
        TEST_CHECK(harness.gateway->session_keys().has_value());
        TEST_CHECK(harness.gateway->session_keys()->msk == peer_keys.msk);
        TEST_CHECK(harness.gateway->session_keys()->emsk == peer_keys.emsk);
    }

    {
        Harness harness;
        Bytes challenge;
        TEST_CHECK_STATUS(runner, harness.create_challenge(1, 1, 0, patterned_rand(0x20),
                                                            challenge));
        ParsedFrame original;
        TEST_CHECK_STATUS(runner, decode_frame(ByteView{challenge}, original));

        const Bytes downgraded = rebuild_challenge_with_kdf_list(original, {1});
        ChallengeVerdict verdict;
        Status downgrade_status =
            harness.guard->inspect(ByteView{downgraded}, verdict);
        TEST_CHECK(!downgrade_status.ok());
        TEST_CHECK_EQ(runner, downgrade_status.code, Error::KdfDowngrade);

        const Bytes reordered = rebuild_challenge_with_kdf_list(original, {2, 1});
        ChallengeVerdict reordered_verdict;
        Status reorder_status =
            harness.guard->inspect(ByteView{reordered}, reordered_verdict);
        TEST_CHECK(!reorder_status.ok());
        TEST_CHECK_EQ(runner, reorder_status.code, Error::KdfBidMismatch);
    }

    {
        Harness harness;
        Bytes challenge;
        TEST_CHECK_STATUS(runner, harness.create_challenge(1, 1, 0, patterned_rand(0x30),
                                                            challenge));
        ParsedFrame original;
        TEST_CHECK_STATUS(runner, decode_frame(ByteView{challenge}, original));

        Bytes amf_cleared = challenge;
        const std::size_t amf_high_offset = original.autn()->offset + 2 + 6;
        amf_cleared[amf_high_offset] = 0x00;

        ChallengeVerdict verdict;
        Status status = harness.guard->inspect(ByteView{amf_cleared}, verdict);
        TEST_CHECK(!status.ok());
        TEST_CHECK_EQ(runner, status.code, Error::AmfSeparationBitClear);
        TEST_CHECK(!verdict.amf_separation_bit_set);
    }

    {
        Harness harness(2, false);
        harness.guard->sqn_window().set_last_seq(0, 5);

        Bytes stale_challenge;
        TEST_CHECK_STATUS(runner, harness.create_challenge(1, 1, 0, patterned_rand(0x40),
                                                           stale_challenge));

        ChallengeVerdict verdict;
        Status replay_status =
            harness.guard->inspect(ByteView{stale_challenge}, verdict);
        TEST_CHECK(!replay_status.ok());
        TEST_CHECK_EQ(runner, replay_status.code, Error::SqnReplay);
        TEST_CHECK(runner, !verdict.sync_failure.empty());
        TEST_CHECK_EQ(runner, verdict.sync_failures_sent, 1U);

        ParsedFrame sync_frame;
        TEST_CHECK_STATUS(runner,
                          decode_frame(ByteView{verdict.sync_failure}, sync_frame));
        TEST_CHECK_EQ(runner, sync_frame.subtype,
                      static_cast<Byte>(AkaSubtype::SyncFailure));
        TEST_CHECK_EQ(runner, sync_frame.auts()->value.size(), kAutsLength);

        GatewayReply sync_reply;
        Status sync_status =
            harness.gateway->handle_frame(ByteView{verdict.sync_failure}, sync_reply);
        TEST_CHECK_STATUS(runner, sync_status);
        TEST_CHECK(sync_reply.recovered_sqn.has_value());
        TEST_CHECK_EQ(runner, sync_reply.recovered_sqn->seq, 5ULL);
        TEST_CHECK_EQ(runner, sync_reply.recovered_sqn->ind, static_cast<std::uint8_t>(0));
        TEST_CHECK_EQ(runner, sync_reply.resync_count, 1U);
        TEST_CHECK_EQ(runner, harness.gateway->state(), GatewayState::ResyncPending);

        Bytes recovered_challenge;
        TEST_CHECK_STATUS(runner,
                          harness.create_challenge(2, 6, 0, patterned_rand(0x50),
                                                   recovered_challenge));
        ChallengeVerdict recovered_verdict;
        Status recovered_guard_status =
            harness.guard->inspect(ByteView{recovered_challenge}, recovered_verdict);
        TEST_CHECK_STATUS(runner, recovered_guard_status);
        TEST_CHECK(recovered_verdict.at_mac_valid);

        Bytes recovered_response = harness.build_honest_response(recovered_challenge);
        TEST_CHECK(runner, !recovered_response.empty());
        GatewayReply final_reply;
        Status final_status =
            harness.gateway->handle_frame(ByteView{recovered_response}, final_reply);
        TEST_CHECK_STATUS(runner, final_status);
        TEST_CHECK(runner, final_reply.authentication_succeeded);
        TEST_CHECK_EQ(runner, harness.gateway->state(), GatewayState::Authenticated);
        TEST_CHECK_EQ(runner, harness.gateway->resync_count(), 1U);
    }

    {
        Harness harness(2, true);
        Bytes current_challenge;
        TEST_CHECK_STATUS(runner, harness.create_challenge(1, 1, 0, patterned_rand(0x60),
                                                           current_challenge));

        for (int iteration = 1; iteration <= 3; ++iteration) {
            ParsedFrame current_frame;
            TEST_CHECK_STATUS(runner,
                              decode_frame(ByteView{current_challenge}, current_frame));
            const FixedBytes<16> current_rand = rand_from_frame(current_frame);

            FixedBytes<14> auts{};
            const std::uint64_t local_sqn = compose_sqn(100ULL + iteration, 0);
            TEST_CHECK_STATUS(runner,
                              harness.milenage.generate_auts(current_rand, local_sqn, auts));
            const Bytes sync_failure =
                build_sync_failure_frame(current_frame.identifier, ByteView{auts});

            GatewayReply reply;
            Status handle_status =
                harness.gateway->handle_frame(ByteView{sync_failure}, reply);

            if (iteration < 3) {
                TEST_CHECK_STATUS(runner, handle_status);
                TEST_CHECK(runner, reply.challenge_issued);
                TEST_CHECK_EQ(runner, reply.resync_count,
                              static_cast<std::size_t>(iteration));
                TEST_CHECK(runner, !reply.frame.empty());
                current_challenge = reply.frame;
            } else {
                TEST_CHECK(!handle_status.ok());
                TEST_CHECK_EQ(runner, handle_status.code, Error::ResyncLimitExceeded);
                TEST_CHECK_EQ(runner, reply.resync_count, 2U);
                TEST_CHECK_EQ(runner, harness.gateway->state(), GatewayState::Failed);
            }
        }
    }

    {
        Harness harness;
        Bytes challenge;
        TEST_CHECK_STATUS(runner, harness.create_challenge(1, 1, 0, patterned_rand(0x70),
                                                            challenge));
        Bytes response = harness.build_honest_response(challenge);
        TEST_CHECK(runner, !response.empty());

        ParsedFrame response_frame;
        TEST_CHECK_STATUS(runner, decode_frame(ByteView{response}, response_frame));
        const std::size_t mac_offset = response_frame.mac()->offset + 2;
        Bytes tampered_response = response;
        tampered_response[mac_offset] ^= 0x80;

        GatewayReply reply;
        Status status = harness.gateway->handle_frame(ByteView{tampered_response}, reply);
        TEST_CHECK(!status.ok());
        TEST_CHECK_EQ(runner, status.code, Error::MacMismatch);
        TEST_CHECK_EQ(runner, harness.gateway->state(), GatewayState::Failed);
        TEST_CHECK(runner, !reply.frame.empty());
    }

    {
        Harness harness;
        Bytes challenge;
        TEST_CHECK_STATUS(runner, harness.create_challenge(1, 1, 0, patterned_rand(0x78),
                                                            challenge));
        Bytes response = harness.build_honest_response(challenge);
        TEST_CHECK(runner, !response.empty());

        ParsedFrame valid_response;
        TEST_CHECK_STATUS(runner, decode_frame(ByteView{response}, valid_response));
        const std::size_t res_offset = valid_response.res()->offset + 2;
        Bytes res_tampered = response;
        res_tampered[res_offset] ^= 0x01;

        GatewayReply res_reply;
        Status res_status =
            harness.gateway->handle_frame(ByteView{res_tampered}, res_reply);
        TEST_CHECK(!res_status.ok());
        TEST_CHECK_EQ(runner, res_status.code, Error::ResMismatch);
    }
}

}  // namespace eapaka_test
