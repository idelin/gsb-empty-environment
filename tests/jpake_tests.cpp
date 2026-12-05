#include "jpake/jpake.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

int g_check_count = 0;
int g_failure_count = 0;

#define JP_CHECK(condition)                                                                   \
    do {                                                                                       \
        ++g_check_count;                                                                       \
        if (!(condition)) {                                                                    \
            ++g_failure_count;                                                                 \
            std::fprintf(stderr, "CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        }                                                                                      \
    } while (0)

bool expect_error_code(const std::function<void()>& action, jpake::ErrorCode expected) {
    try {
        action();
    } catch (const jpake::JpakeError& error) {
        return error.code() == expected;
    } catch (const std::exception&) {
        return false;
    }
    return false;
}

#define JP_EXPECT_CODE(expression, code) \
    JP_CHECK(expect_error_code([&]() { expression; }, jpake::ErrorCode::code))

std::string to_hex(const jpake::Bytes& data) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(data.size() * 2U);
    for (std::size_t i = 0; i < data.size(); ++i) {
        result[2U * i] = digits[data[i] >> 4];
        result[2U * i + 1U] = digits[data[i] & 0x0fU];
    }
    return result;
}

template <std::size_t Size>
std::string to_hex(const jpake::FixedBytes<Size>& data) {
    return to_hex(jpake::Bytes(data.begin(), data.end()));
}

jpake::Bytes identity_bytes(const char* identity) {
    const auto* begin = reinterpret_cast<const std::uint8_t*>(identity);
    return jpake::Bytes(begin, begin + std::strlen(identity));
}

jpake::SessionConfig make_config(const char* local_id, const char* peer_id,
                                 const char* password, jpake::Role role,
                                 jpake::RandomBytes random_source = {}) {
    jpake::SessionConfig config;
    config.local_id = local_id;
    config.peer_id = peer_id;
    config.password = password;
    config.role = role;
    config.random_source = std::move(random_source);
    return config;
}

struct FullExchange {
    std::unique_ptr<jpake::Session> alice;
    std::unique_ptr<jpake::Session> bob;
    jpake::Bytes alice_round1;
    jpake::Bytes bob_round1;
    jpake::Bytes alice_round2;
    jpake::Bytes bob_round2;
    jpake::Bytes alice_confirmation;
    jpake::Bytes bob_confirmation;
};

FullExchange make_full_exchange(const char* alice_password = "correct horse battery staple",
                                const char* bob_password = "correct horse battery staple") {
    FullExchange exchange;
    exchange.alice = std::make_unique<jpake::Session>(
        make_config("alice", "bob", alice_password, jpake::Role::Initiator));
    exchange.bob = std::make_unique<jpake::Session>(
        make_config("bob", "alice", bob_password, jpake::Role::Responder));

    exchange.alice_round1 = exchange.alice->create_round1();
    exchange.bob_round1 = exchange.bob->create_round1();
    exchange.alice->receive_round1(exchange.bob_round1);
    exchange.bob->receive_round1(exchange.alice_round1);

    exchange.alice_round2 = exchange.alice->create_round2();
    exchange.bob_round2 = exchange.bob->create_round2();
    exchange.alice->receive_round2(exchange.bob_round2);
    exchange.bob->receive_round2(exchange.alice_round2);

    exchange.alice_confirmation = exchange.alice->create_confirmation();
    exchange.bob_confirmation = exchange.bob->create_confirmation();
    return exchange;
}

std::array<jpake::Point, 4> transcript_from_round1(
    const jpake::Bytes& initiator_round1, const jpake::Bytes& responder_round1) {
    const jpake::Round1Message initiator = jpake::Round1Message::decode(initiator_round1);
    const jpake::Round1Message responder = jpake::Round1Message::decode(responder_round1);
    return {initiator.entries[0].public_point, initiator.entries[1].public_point,
            responder.entries[0].public_point, responder.entries[1].public_point};
}

jpake::Sha256Digest derive_confirmation_key(const jpake::Sha256Digest& key) {
    jpake::Bytes input(key.begin(), key.end());
    const std::string_view domain = "JPAKE_KC";
    input.insert(input.end(), domain.begin(), domain.end());
    return jpake::Sha256::digest(input);
}

jpake::Bytes expected_confirmation_tag(const jpake::Sha256Digest& confirmation_key,
                                       const char* sender, const char* peer,
                                       const std::array<jpake::Point, 4>& transcript) {
    const jpake::Bytes message =
        jpake::build_confirmation_message(identity_bytes(sender), identity_bytes(peer),
                                            transcript);
    return jpake::to_bytes(jpake::hmac_sha256(confirmation_key, message));
}

struct ScriptedFirstScalarRandom {
    std::uint64_t state = 0x9e3779b97f4a7c15ULL;
    int call_count = 0;

    void operator()(std::uint8_t* output, std::size_t size) {
        if (call_count == 0 && size == 32U) {
            std::memset(output, 0, size);
            output[size - 1U] = 1;  // Force Alice's G1 = 1*G for deterministic cancellation.
            ++call_count;
            return;
        }
        ++call_count;
        for (std::size_t i = 0; i < size; ++i) {
            std::uint64_t value = (state += 0x9e3779b97f4a7c15ULL);
            value ^= value >> 30;
            value *= 0xbf58476d1ce4e5b9ULL;
            value ^= value >> 27;
            value *= 0x94d049bb133111ebULL;
            value ^= value >> 31;
            output[i] = static_cast<std::uint8_t>(value & 0xffU);
        }
    }
};

struct Round2Victim {
    std::unique_ptr<jpake::Session> alice;
    jpake::Bytes alice_round1;
    jpake::Bytes bob_round1;
};

Round2Victim make_round2_victim() {
    Round2Victim victim;
    victim.alice = std::make_unique<jpake::Session>(
        make_config("alice", "bob", "round-two-victim-password", jpake::Role::Initiator));
    victim.alice_round1 = victim.alice->create_round1();

    jpake::Session bob(make_config("bob", "alice", "round-two-victim-password",
                                   jpake::Role::Responder));
    victim.bob_round1 = bob.create_round1();
    victim.alice->receive_round1(victim.bob_round1);
    const jpake::Bytes alice_round2 = victim.alice->create_round2();
    JP_CHECK(alice_round2.size() == 174U);
    return victim;
}

void test_sha256_and_hmac_vectors() {
    JP_CHECK(to_hex(jpake::Sha256::digest("")) ==
             "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    JP_CHECK(to_hex(jpake::Sha256::digest("abc")) ==
             "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    JP_CHECK(to_hex(jpake::Sha256::digest(
                 "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")) ==
             "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

    const jpake::Bytes key(20U, 0x0bU);
    const jpake::Bytes message = identity_bytes("Hi There");
    const jpake::HmacSha256Tag tag = jpake::hmac_sha256(key, message);
    JP_CHECK(to_hex(jpake::Bytes(tag.begin(), tag.end())) ==
             "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    JP_CHECK(!jpake::constant_time_equal(tag, jpake::HmacSha256Tag{}));
}

void test_p256_arithmetic_and_point_validation() {
    const jpake::Point& generator = jpake::p256_generator();
    const jpake::Bytes generator_wire = jpake::encode_uncompressed_point(generator);
    JP_CHECK(generator_wire.size() == 65U);
    JP_CHECK(to_hex(generator_wire) ==
             "046b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296"
             "4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5");

    const jpake::Point one_times_g =
        jpake::scalar_multiply(generator, jpake::U256::one());
    JP_CHECK(jpake::same_point(one_times_g, generator));

    const jpake::Point two_times_g =
        jpake::scalar_multiply(generator, jpake::U256::from_u64(2));
    JP_CHECK(jpake::same_point(two_times_g, jpake::point_add(generator, generator)));
    JP_CHECK(jpake::is_valid_curve_point(two_times_g));

    const jpake::Point n_times_g = jpake::scalar_multiply(generator, jpake::p256_n());
    JP_CHECK(n_times_g.infinity);

    const jpake::U256 n_minus_one =
        jpake::sub_mod(jpake::p256_n(), jpake::U256::one(), jpake::p256_n());
    const jpake::Point n_minus_one_times_g = jpake::scalar_multiply(generator, n_minus_one);
    const jpake::Point negative_generator{
        generator.x,
        jpake::sub_mod(jpake::p256_p(), generator.y, jpake::p256_p()), false};
    JP_CHECK(jpake::same_point(n_minus_one_times_g, negative_generator));

    JP_CHECK(jpake::mul_mod(jpake::U256::from_u64(2), jpake::U256::from_u64(3),
                           jpake::U256::from_u64(5)) == jpake::U256::one());

    jpake::Bytes bad_prefix(65U, 0x04U);
    bad_prefix[0] = 0x03U;
    JP_EXPECT_CODE(jpake::decode_uncompressed_point(bad_prefix), InvalidPointFormat);

    jpake::Bytes short_point(64U, 0x04U);
    JP_EXPECT_CODE(jpake::decode_uncompressed_point(short_point), InvalidEncoding);

    jpake::Bytes zero_infinity_like(65U, 0x00U);
    zero_infinity_like[0] = 0x04U;
    JP_EXPECT_CODE(jpake::decode_uncompressed_point(zero_infinity_like), InvalidCurvePoint);

    jpake::Point off_curve{jpake::U256::from_u64(1), jpake::U256::from_u64(1), false};
    JP_CHECK(!jpake::is_valid_curve_point(off_curve));
    JP_EXPECT_CODE(jpake::encode_uncompressed_point(jpake::Point{}), InfinityPoint);

    jpake::Bytes coordinate_over_p;
    coordinate_over_p.push_back(0x04U);
    const jpake::FixedBytes<32> p_bytes = jpake::p256_p().to_bytes_be();
    coordinate_over_p.insert(coordinate_over_p.end(), p_bytes.begin(), p_bytes.end());
    const jpake::FixedBytes<32> gy_bytes = generator.y.to_bytes_be();
    coordinate_over_p.insert(coordinate_over_p.end(), gy_bytes.begin(), gy_bytes.end());
    JP_EXPECT_CODE(jpake::decode_uncompressed_point(coordinate_over_p), InvalidCurvePoint);
}

void test_normal_bidirectional_negotiation() {
    FullExchange exchange = make_full_exchange();

    JP_CHECK(exchange.alice->state() == jpake::SessionState::KeyDerived);
    JP_CHECK(exchange.bob->state() == jpake::SessionState::KeyDerived);
    JP_EXPECT_CODE(exchange.alice->session_key(), NotConfirmed);
    JP_EXPECT_CODE(exchange.bob->session_key(), NotConfirmed);

    JP_CHECK(exchange.alice_round1.size() == 348U);
    JP_CHECK(exchange.bob_round1.size() == 348U);
    JP_CHECK(exchange.alice_round2.size() == 174U);
    JP_CHECK(exchange.bob_round2.size() == 174U);
    JP_CHECK(exchange.alice_confirmation.size() == 36U);
    JP_CHECK(exchange.bob_confirmation.size() == 36U);

    const std::array<jpake::Point, 4> transcript =
        transcript_from_round1(exchange.alice_round1, exchange.bob_round1);
    for (const jpake::Point& point : transcript) {
        JP_CHECK(jpake::is_valid_curve_point(point));
    }

    exchange.alice->receive_confirmation(exchange.bob_confirmation);
    exchange.bob->receive_confirmation(exchange.alice_confirmation);

    JP_CHECK(exchange.alice->state() == jpake::SessionState::Confirmed);
    JP_CHECK(exchange.bob->state() == jpake::SessionState::Confirmed);

    const jpake::Sha256Digest alice_key = exchange.alice->session_key();
    const jpake::Sha256Digest bob_key = exchange.bob->session_key();
    JP_CHECK(jpake::constant_time_equal(alice_key, bob_key));
    JP_CHECK(!jpake::constant_time_equal(alice_key, jpake::Sha256Digest{}));

    const jpake::Sha256Digest confirmation_key = derive_confirmation_key(alice_key);
    const jpake::Bytes expected_alice_tag =
        expected_confirmation_tag(confirmation_key, "alice", "bob", transcript);
    const jpake::Bytes expected_bob_tag =
        expected_confirmation_tag(confirmation_key, "bob", "alice", transcript);

    const jpake::ConfirmationMessage alice_tag =
        jpake::ConfirmationMessage::decode(exchange.alice_confirmation);
    const jpake::ConfirmationMessage bob_tag =
        jpake::ConfirmationMessage::decode(exchange.bob_confirmation);
    JP_CHECK(jpake::constant_time_equal(jpake::to_bytes(alice_tag.tag), expected_alice_tag));
    JP_CHECK(jpake::constant_time_equal(jpake::to_bytes(bob_tag.tag), expected_bob_tag));
}

void test_password_scalar_normalization() {
    const jpake::U256 first = jpake::normalize_password_scalar("pairwise-gsb-passphrase");
    const jpake::U256 second = jpake::normalize_password_scalar("pairwise-gsb-passphrase");
    const jpake::U256 changed = jpake::normalize_password_scalar("pairwise-gsb-passphrase ");

    JP_CHECK(!first.is_zero());
    JP_CHECK(compare_u256(first, jpake::p256_n()) < 0);
    JP_CHECK(first == second);
    JP_CHECK(first != changed);

    const jpake::U256 empty_like = jpake::normalize_password_scalar("");
    JP_CHECK(!empty_like.is_zero());
    JP_CHECK(compare_u256(empty_like, jpake::p256_n()) < 0);
}

void test_confirmation_tag_tamper() {
    FullExchange exchange = make_full_exchange();
    jpake::Bytes tampered_bob_tag = exchange.bob_confirmation;
    tampered_bob_tag[8] ^= 0x01U;  // Inside the 32-byte HMAC payload after its length prefix.

    JP_EXPECT_CODE(exchange.alice->receive_confirmation(tampered_bob_tag),
                   ConfirmationMismatch);
    JP_CHECK(exchange.alice->state() == jpake::SessionState::Locked);

    exchange.bob->receive_confirmation(exchange.alice_confirmation);
    JP_CHECK(exchange.bob->state() == jpake::SessionState::Confirmed);
    JP_CHECK(!jpake::constant_time_equal(exchange.bob->session_key(),
                                        jpake::Sha256Digest{}));
}

void test_wrong_password_confirmation_fails_and_locks() {
    FullExchange exchange = make_full_exchange("shared-secret", "different-secret");

    JP_CHECK(exchange.alice->state() == jpake::SessionState::KeyDerived);
    JP_CHECK(exchange.bob->state() == jpake::SessionState::KeyDerived);

    JP_EXPECT_CODE(exchange.alice->receive_confirmation(exchange.bob_confirmation),
                   ConfirmationMismatch);
    JP_CHECK(exchange.alice->state() == jpake::SessionState::Locked);
    JP_CHECK(exchange.alice->error_code() == jpake::ErrorCode::ConfirmationMismatch);

    JP_EXPECT_CODE(exchange.bob->receive_confirmation(exchange.alice_confirmation),
                   ConfirmationMismatch);
    JP_CHECK(exchange.bob->state() == jpake::SessionState::Locked);

    JP_EXPECT_CODE(exchange.alice->session_key(), Locked);
    JP_EXPECT_CODE(exchange.bob->session_key(), Locked);
}

void test_round1_proof_tampering_and_malformed_frames() {
    jpake::Session alice(make_config("alice", "bob", "tamper-password",
                                     jpake::Role::Initiator));
    const jpake::Bytes alice_round1 = alice.create_round1();

    jpake::Session bob(make_config("bob", "alice", "tamper-password",
                                   jpake::Role::Responder));
    const jpake::Bytes bob_round1 = bob.create_round1();

    jpake::Bytes prefix_tampered = bob_round1;
    prefix_tampered[4] = 0x03U;
    JP_EXPECT_CODE(alice.receive_round1(prefix_tampered), InvalidPointFormat);
    JP_CHECK(alice.state() == jpake::SessionState::Locked);

    jpake::Session second_alice(make_config("alice", "bob", "tamper-password",
                                            jpake::Role::Initiator));
    second_alice.create_round1();
    jpake::Round1Message proof_message = jpake::Round1Message::decode(bob_round1);
    proof_message.entries[0].proof.response = jpake::U256::one();
    const jpake::Bytes proof_tampered = proof_message.encode();
    JP_EXPECT_CODE(second_alice.receive_round1(proof_tampered), InvalidProof);
    JP_CHECK(second_alice.state() == jpake::SessionState::Locked);

    jpake::Session third_alice(make_config("alice", "bob", "tamper-password",
                                           jpake::Role::Initiator));
    third_alice.create_round1();
    JP_EXPECT_CODE(third_alice.receive_round1(jpake::Bytes{}), InvalidEncoding);

    jpake::Bytes truncated = bob_round1;
    truncated.pop_back();
    jpake::Session truncated_alice(make_config("alice", "bob", "tamper-password",
                                               jpake::Role::Initiator));
    truncated_alice.create_round1();
    JP_EXPECT_CODE(truncated_alice.receive_round1(truncated), InvalidEncoding);

    jpake::Bytes trailing = bob_round1;
    trailing.push_back(0x00U);
    jpake::Session trailing_alice(make_config("alice", "bob", "tamper-password",
                                              jpake::Role::Initiator));
    trailing_alice.create_round1();
    JP_EXPECT_CODE(trailing_alice.receive_round1(trailing), InvalidEncoding);
}

void test_round1_identity_binding_and_reflection_blocked() {
    jpake::Session alice(make_config("alice", "bob", "identity-password",
                                     jpake::Role::Initiator));
    const jpake::Bytes alice_round1 = alice.create_round1();

    // The exact message is reflected back to its creator. Its ZKP is bound to
    // ID "alice", while this session expects the peer identity "bob".
    JP_EXPECT_CODE(alice.receive_round1(alice_round1), InvalidProof);
    JP_CHECK(alice.state() == jpake::SessionState::Locked);

    jpake::Session fresh_alice(make_config("alice", "bob", "identity-password",
                                            jpake::Role::Initiator));
    fresh_alice.create_round1();

    jpake::Session mallory(make_config("mallory", "bob", "identity-password",
                                       jpake::Role::Initiator));
    const jpake::Bytes mallory_round1 = mallory.create_round1();
    JP_EXPECT_CODE(fresh_alice.receive_round1(mallory_round1), InvalidProof);
    JP_CHECK(fresh_alice.state() == jpake::SessionState::Locked);

    bool same_identity_rejected = expect_error_code(
        []() {
            jpake::Session bad(make_config("same", "same", "identity-password",
                                            jpake::Role::Initiator));
            (void)bad;
        },
        jpake::ErrorCode::IdentityMismatch);
    JP_CHECK(same_identity_rejected);
}

void test_round2_base_and_identity_binding() {
    Round2Victim wrong_base_victim = make_round2_victim();
    const jpake::U256 wrong_base_secret = jpake::U256::from_u64(0x123456789abcdef0ULL);
    const jpake::Point wrong_base_public =
        jpake::scalar_multiply(jpake::p256_generator(), wrong_base_secret);
    const jpake::SchnorrProof wrong_base_proof = jpake::sign_schnorr(
        jpake::p256_generator(), wrong_base_public, wrong_base_secret, "bob",
        jpake::RandomBytes(jpake::default_random_bytes));
    jpake::Round2Message wrong_base_message;
    wrong_base_message.public_point = wrong_base_public;
    wrong_base_message.proof = wrong_base_proof;
    JP_EXPECT_CODE(wrong_base_victim.alice->receive_round2(wrong_base_message.encode()),
                   InvalidProof);
    JP_CHECK(wrong_base_victim.alice->state() == jpake::SessionState::Locked);

    Round2Victim wrong_identity_victim = make_round2_victim();
    const jpake::Round1Message alice_r1 =
        jpake::Round1Message::decode(wrong_identity_victim.alice_round1);
    const jpake::Round1Message bob_r1 =
        jpake::Round1Message::decode(wrong_identity_victim.bob_round1);
    const jpake::Point& g1 = alice_r1.entries[0].public_point;
    const jpake::Point& g2 = alice_r1.entries[1].public_point;
    const jpake::Point& g3 = bob_r1.entries[0].public_point;
    const jpake::Point& g4 = bob_r1.entries[1].public_point;
    (void)g4;
    const jpake::Point expected_peer_base =
        jpake::point_add(jpake::point_add(g3, g1), g2);  // G_B for Alice's peer
    JP_CHECK(jpake::is_valid_curve_point(expected_peer_base));

    const jpake::U256 forged_secret = jpake::U256::from_u64(0x0fedcba987654321ULL);
    const jpake::Point forged_public =
        jpake::scalar_multiply(expected_peer_base, forged_secret);
    const jpake::SchnorrProof wrong_identity_proof = jpake::sign_schnorr(
        expected_peer_base, forged_public, forged_secret, "eve",
        jpake::RandomBytes(jpake::default_random_bytes));
    jpake::Round2Message wrong_identity_message;
    wrong_identity_message.public_point = forged_public;
    wrong_identity_message.proof = wrong_identity_proof;
    JP_EXPECT_CODE(wrong_identity_victim.alice->receive_round2(
                       wrong_identity_message.encode()),
                   InvalidProof);
    JP_CHECK(wrong_identity_victim.alice->state() == jpake::SessionState::Locked);

    // A proof over the correct base but with another wrong sender identity is rejected.
    Round2Victim repeat_victim = make_round2_victim();
    const jpake::SchnorrProof correct_base_wrong_id = jpake::sign_schnorr(
        expected_peer_base, forged_public, forged_secret, "mallory",
        jpake::RandomBytes(jpake::default_random_bytes));
    jpake::Round2Message repeat_message;
    repeat_message.public_point = forged_public;
    repeat_message.proof = correct_base_wrong_id;
    JP_EXPECT_CODE(repeat_victim.alice->receive_round2(repeat_message.encode()),
                   InvalidProof);
    JP_CHECK(repeat_victim.alice->state() == jpake::SessionState::Locked);
}

void test_degenerate_generator_injection_blocked() {
    ScriptedFirstScalarRandom scripted_rng;
    jpake::SessionConfig config = make_config(
        "alice", "bob", "degenerate-password", jpake::Role::Initiator,
        [&scripted_rng](std::uint8_t* output, std::size_t size) {
            scripted_rng(output, size);
        });
    jpake::Session victim(std::move(config));
    const jpake::Bytes victim_round1 = victim.create_round1();
    const jpake::Round1Message victim_message = jpake::Round1Message::decode(victim_round1);
    JP_CHECK(jpake::same_point(victim_message.entries[0].public_point,
                               jpake::p256_generator()));

    const jpake::Point g3 = jpake::p256_generator();  // x3 = 1
    const jpake::U256 x4 =
        jpake::sub_mod(jpake::p256_n(), jpake::U256::from_u64(2), jpake::p256_n());
    const jpake::Point g4 = jpake::scalar_multiply(jpake::p256_generator(), x4);
    JP_CHECK(jpake::is_valid_curve_point(g4));

    jpake::Round1Message evil;
    evil.entries[0].public_point = g3;
    evil.entries[0].proof = jpake::sign_schnorr(
        jpake::p256_generator(), g3, jpake::U256::one(), "bob",
        jpake::RandomBytes(jpake::default_random_bytes));
    evil.entries[1].public_point = g4;
    evil.entries[1].proof = jpake::sign_schnorr(
        jpake::p256_generator(), g4, x4, "bob",
        jpake::RandomBytes(jpake::default_random_bytes));

    JP_EXPECT_CODE(victim.receive_round1(evil.encode()), DegenerateGenerator);
    JP_CHECK(victim.state() == jpake::SessionState::Locked);
}

void test_state_machine_transitions() {
    jpake::Session session(make_config("state-a", "state-b", "state-password",
                                       jpake::Role::Initiator));
    JP_CHECK(session.state() == jpake::SessionState::Init);
    JP_EXPECT_CODE(session.create_round2(), InvalidState);
    JP_EXPECT_CODE(session.create_confirmation(), InvalidState);
    JP_EXPECT_CODE(session.session_key(), NotConfirmed);

    const jpake::Bytes round1 = session.create_round1();
    JP_CHECK(session.state() == jpake::SessionState::Round1Sent);
    JP_EXPECT_CODE(session.receive_round2(jpake::Bytes{}), InvalidState);
    JP_EXPECT_CODE(session.receive_confirmation(jpake::Bytes{}), InvalidState);

    session.abort();
    JP_CHECK(session.state() == jpake::SessionState::Locked);
    JP_EXPECT_CODE(session.create_round1(), Locked);
    JP_EXPECT_CODE(session.session_key(), Locked);
    (void)round1;
}

struct TestCase {
    const char* name;
    void (*function)();
};

const std::vector<TestCase> kTests = {
    {"sha256_and_hmac_vectors", test_sha256_and_hmac_vectors},
    {"p256_arithmetic_and_point_validation", test_p256_arithmetic_and_point_validation},
    {"normal_bidirectional_negotiation", test_normal_bidirectional_negotiation},
    {"password_scalar_normalization", test_password_scalar_normalization},
    {"confirmation_tag_tamper", test_confirmation_tag_tamper},
    {"wrong_password_confirmation_fails_and_locks",
     test_wrong_password_confirmation_fails_and_locks},
    {"round1_proof_tampering_and_malformed_frames",
     test_round1_proof_tampering_and_malformed_frames},
    {"round1_identity_binding_and_reflection_blocked",
     test_round1_identity_binding_and_reflection_blocked},
    {"round2_base_and_identity_binding", test_round2_base_and_identity_binding},
    {"degenerate_generator_injection_blocked", test_degenerate_generator_injection_blocked},
    {"state_machine_transitions", test_state_machine_transitions},
};

}  // namespace

int main() {
    for (const TestCase& test : kTests) {
        const int before = g_failure_count;
        std::cout << "[ RUN      ] " << test.name << '\n';
        try {
            test.function();
        } catch (const std::exception& error) {
            ++g_failure_count;
            std::fprintf(stderr, "unexpected exception in %s: %s\n", test.name,
                         error.what());
        }
        if (g_failure_count == before) {
            std::cout << "[       OK ] " << test.name << '\n';
        } else {
            std::cout << "[  FAILED  ] " << test.name << '\n';
        }
    }

    std::cout << "\n" << g_check_count << " checks, " << g_failure_count << " failures\n";
    return g_failure_count == 0 ? 0 : 1;
}
