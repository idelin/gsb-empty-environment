#include <cassert>
#include <cstring>
#include <iostream>
#include <thread>
#include <vector>

#include "nrpc/secure_channel.hpp"
#include "reference_crypto.hpp"

namespace {

int g_failures = 0;

#define NRPC_CHECK(condition)                                                                 \
    do {                                                                                     \
        if (!(condition)) {                                                                  \
            std::cerr << "CHECK failed: " << __FILE__ << ':' << __LINE__                     \
                      << " [" << #condition << "]\n";                                        \
            ++g_failures;                                                                    \
        }                                                                                    \
    } while (0)

#define NRPC_CHECK_STATUS(actual_outcome, expected_status)                                    \
    do {                                                                                     \
        const nrpc::Status nrpc_actual_status = (actual_outcome).status;                    \
        if (nrpc_actual_status != (expected_status)) {                                        \
            std::cerr << "STATUS failed: " << __FILE__ << ':' << __LINE__                    \
                      << " expected " << nrpc::status_message(expected_status)               \
                      << " got " << nrpc::status_message(nrpc_actual_status) << '\n';        \
            ++g_failures;                                                                    \
        }                                                                                    \
    } while (0)

int hex_value(char character) {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}

std::vector<std::uint8_t> hex_bytes(const std::string& text) {
    std::vector<std::uint8_t> bytes;
    bytes.reserve(text.size() / 2);
    for (std::size_t index = 0; index + 1 < text.size(); index += 2) {
        const int high = hex_value(text[index]);
        const int low = hex_value(text[index + 1]);
        assert(high >= 0 && low >= 0);
        bytes.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return bytes;
}

template <std::size_t Size>
std::array<std::uint8_t, Size> hex_array(const char* text) {
    const std::vector<std::uint8_t> bytes = hex_bytes(text);
    assert(bytes.size() == Size);
    std::array<std::uint8_t, Size> result{};
    std::copy(bytes.begin(), bytes.end(), result.begin());
    return result;
}

std::string hex_string(const std::uint8_t* data, std::size_t length) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(length * 2);
    for (std::size_t index = 0; index < length; ++index) {
        result[index * 2] = digits[data[index] >> 4];
        result[index * 2 + 1] = digits[data[index] & 0x0F];
    }
    return result;
}

#define NRPC_CHECK_HEX(actual, expected_hex)                                                  \
    do {                                                                                     \
        const std::vector<std::uint8_t> expected_bytes = hex_bytes(expected_hex);             \
        const auto& actual_value = (actual);                                                 \
        if (actual_value.size() != expected_bytes.size() ||                                   \
            std::memcmp(actual_value.data(), expected_bytes.data(),                          \
                        expected_bytes.size()) != 0) {                                       \
            std::cerr << "HEX failed: " << __FILE__ << ':' << __LINE__ << " expected "        \
                      << expected_hex << " got "                                             \
                      << hex_string(actual_value.data(), actual_value.size()) << '\n';       \
            ++g_failures;                                                                    \
        }                                                                                    \
    } while (0)

constexpr std::uint32_t kLegalFlags =
    nrpc::negotiate_flags::kHardenedRequired |
    nrpc::negotiate_flags::kAuthenticatedRpcLsass;

struct ChannelFixture {
    nrpc::CryptoCallbacks crypto;
    nrpc::SessionKey machine_nt_hash{};
    nrpc::SessionKey session_key{};
    nrpc::Challenge client_challenge{};
    nrpc::Challenge server_challenge{};
    nrpc::Credential client_credential{};
    nrpc::Credential server_credential{};
    nrpc::ChannelKey channel{"DC01$", 1};
};

ChannelFixture make_fixture(const nrpc::ChannelKey& channel = {"DC01$", 1}) {
    ChannelFixture fixture;
    fixture.crypto = nrpc_test::make_callbacks();
    fixture.channel = channel;
    fixture.machine_nt_hash = hex_array<16>("0102030405060708090a0b0c0d0e0f10");
    fixture.client_challenge = hex_array<8>("1122334455667788");
    fixture.server_challenge = hex_array<8>("8877665544332211");

    NRPC_CHECK(nrpc::derive_aes_sha256_session_key(
                   fixture.crypto, fixture.machine_nt_hash,
                   fixture.client_challenge, fixture.server_challenge,
                   fixture.session_key) == nrpc::Status::Ok);
    NRPC_CHECK(nrpc::compute_netlogon_credential(
                   fixture.crypto, fixture.session_key, fixture.client_challenge,
                   fixture.client_credential) == nrpc::Status::Ok);
    NRPC_CHECK(nrpc::compute_netlogon_credential(
                   fixture.crypto, fixture.session_key, fixture.server_challenge,
                   fixture.server_credential) == nrpc::Status::Ok);
    return fixture;
}

nrpc::HandshakeRequest make_handshake_request(const ChannelFixture& fixture,
                                             std::uint32_t flags = kLegalFlags) {
    return nrpc::HandshakeRequest{
        fixture.channel, fixture.client_challenge, fixture.server_challenge,
        flags, fixture.machine_nt_hash, fixture.client_credential};
}

class ChainClient {
public:
    ChainClient(const nrpc::CryptoCallbacks* crypto,
                const nrpc::SessionKey& session_key,
                const nrpc::Credential& stored_credential)
        : crypto_(crypto), session_key_(session_key), stored_credential_(stored_credential) {}

    nrpc::Authenticator create(std::uint32_t timestamp) const {
        const nrpc::Credential seed =
            nrpc::add_timestamp_to_credential(stored_credential_, timestamp);
        nrpc::Credential credential{};
        const nrpc::Status status =
            nrpc::compute_netlogon_credential(*crypto_, session_key_, seed, credential);
        NRPC_CHECK(status == nrpc::Status::Ok);
        return nrpc::Authenticator{credential, timestamp};
    }

    void accept(const nrpc::Authenticator& authenticator) {
        stored_credential_ = authenticator.credential;
    }

    const nrpc::Credential& stored() const { return stored_credential_; }

private:
    const nrpc::CryptoCallbacks* crypto_;
    nrpc::SessionKey session_key_;
    nrpc::Credential stored_credential_;
};

void test_wire_codec() {
    nrpc::Challenge challenge = hex_array<8>("0102030405060708");
    std::array<std::uint8_t, 8> encoded_challenge{};
    nrpc::encode_challenge(challenge, encoded_challenge.data());
    NRPC_CHECK_HEX(encoded_challenge, "0102030405060708");
    NRPC_CHECK(nrpc::decode_challenge(encoded_challenge.data()) == challenge);

    std::array<std::uint8_t, 4> encoded_flags{};
    nrpc::encode_negotiate_flags(nrpc::negotiate_flags::kAesSha2, encoded_flags.data());
    NRPC_CHECK_HEX(encoded_flags, "00000001");
    NRPC_CHECK(nrpc::decode_negotiate_flags(encoded_flags.data()) ==
               nrpc::negotiate_flags::kAesSha2);

    const nrpc::Authenticator authenticator{
        hex_array<8>("114460e61cd1f70f"), 1700000000u};
    const nrpc::AuthenticatorWire wire = nrpc::encode_authenticator(authenticator);
    NRPC_CHECK_HEX(wire, "114460e61cd1f70f00f15365");
    const nrpc::Authenticator decoded = nrpc::decode_authenticator(wire);
    NRPC_CHECK(decoded.credential == authenticator.credential);
    NRPC_CHECK(decoded.timestamp == authenticator.timestamp);
}

void test_reference_crypto_vectors() {
    const ChannelFixture fixture = make_fixture();

    NRPC_CHECK_HEX(fixture.session_key, "6e8d660d623d0d84db1993dc82f0f87e");
    NRPC_CHECK_HEX(fixture.client_credential, "dc68c29cc058a378");
    NRPC_CHECK_HEX(fixture.server_credential, "4511c807f13ab5ef");

    const std::uint32_t timestamp = 1700000000u;
    const nrpc::Credential client_seed =
        nrpc::add_timestamp_to_credential(fixture.client_credential, timestamp);
    NRPC_CHECK_HEX(client_seed, "dc591602c158a378");

    nrpc::Credential authenticator_credential{};
    NRPC_CHECK(nrpc::compute_netlogon_credential(
                   fixture.crypto, fixture.session_key, client_seed,
                   authenticator_credential) == nrpc::Status::Ok);
    NRPC_CHECK_HEX(authenticator_credential, "114460e61cd1f70f");

    const nrpc::Credential server_seed =
        nrpc::add_timestamp_to_credential(fixture.server_credential, timestamp);
    NRPC_CHECK_HEX(server_seed, "45021c6df13ab5ef");
    nrpc::Credential return_credential{};
    NRPC_CHECK(nrpc::compute_netlogon_credential(
                   fixture.crypto, fixture.session_key, server_seed,
                   return_credential) == nrpc::Status::Ok);
    NRPC_CHECK_HEX(return_credential, "88b6deceaffdc098");
}

void test_legal_handshake_and_chain_update() {
    const ChannelFixture fixture = make_fixture();
    nrpc::SecurityPolicy policy;
    nrpc::SecureChannelAuthority authority(fixture.crypto, policy);

    const nrpc::HandshakeOutcome handshake =
        authority.complete_handshake(make_handshake_request(fixture));
    NRPC_CHECK_STATUS(handshake, nrpc::Status::Ok);
    NRPC_CHECK(handshake.session_key == fixture.session_key);
    NRPC_CHECK(handshake.server_credential == fixture.server_credential);
    NRPC_CHECK(authority.contains_channel(fixture.channel));

    nrpc::ChannelSnapshot snapshot;
    NRPC_CHECK(authority.channel_snapshot(fixture.channel, snapshot));
    NRPC_CHECK(snapshot.client_stored_credential == fixture.client_credential);
    NRPC_CHECK(snapshot.server_stored_credential == fixture.server_credential);
    NRPC_CHECK(!snapshot.has_timestamp);
    NRPC_CHECK(snapshot.accepted_authenticators == 0);

    ChainClient client(&fixture.crypto, fixture.session_key, fixture.client_credential);
    const std::uint32_t timestamp_0 = 1700000000u;
    const nrpc::Authenticator authenticator_0 = client.create(timestamp_0);
    NRPC_CHECK_HEX(authenticator_0.credential, "114460e61cd1f70f");

    const nrpc::AuthenticatorOutcome outcome_0 =
        authority.verify_authenticator(fixture.channel, authenticator_0, timestamp_0);
    NRPC_CHECK_STATUS(outcome_0, nrpc::Status::Ok);
    NRPC_CHECK_HEX(outcome_0.server_authenticator.credential, "88b6deceaffdc098");
    NRPC_CHECK(outcome_0.server_authenticator.timestamp == timestamp_0);
    NRPC_CHECK(outcome_0.accepted_sequence == 1);
    client.accept(authenticator_0);

    NRPC_CHECK(authority.channel_snapshot(fixture.channel, snapshot));
    NRPC_CHECK(snapshot.client_stored_credential == authenticator_0.credential);
    NRPC_CHECK(snapshot.last_timestamp == timestamp_0);
    NRPC_CHECK(snapshot.has_timestamp);
    NRPC_CHECK(snapshot.accepted_authenticators == 1);

    const std::uint32_t timestamp_1 = timestamp_0 + 1;
    const nrpc::Authenticator authenticator_1 = client.create(timestamp_1);
    const nrpc::AuthenticatorOutcome outcome_1 =
        authority.verify_authenticator(fixture.channel, authenticator_1, timestamp_1);
    NRPC_CHECK_STATUS(outcome_1, nrpc::Status::Ok);
    client.accept(authenticator_1);

    const nrpc::Credential expected_server_seed_1 =
        nrpc::add_timestamp_to_credential(fixture.server_credential, timestamp_1);
    nrpc::Credential expected_return_1{};
    NRPC_CHECK(nrpc::compute_netlogon_credential(
                   fixture.crypto, fixture.session_key, expected_server_seed_1,
                   expected_return_1) == nrpc::Status::Ok);
    NRPC_CHECK(nrpc::constant_time_equal(
        outcome_1.server_authenticator.credential, expected_return_1));

    NRPC_CHECK(authority.channel_snapshot(fixture.channel, snapshot));
    NRPC_CHECK(snapshot.client_stored_credential == authenticator_1.credential);
    NRPC_CHECK(snapshot.last_timestamp == timestamp_1);
    NRPC_CHECK(snapshot.accepted_authenticators == 2);

    const nrpc::ChannelKey second_key{"DC02$", 42};
    ChannelFixture second_fixture = make_fixture(second_key);
    const nrpc::HandshakeOutcome second_handshake =
        authority.complete_handshake(make_handshake_request(second_fixture));
    NRPC_CHECK_STATUS(second_handshake, nrpc::Status::Ok);
    NRPC_CHECK(authority.channel_count() == 2);

    nrpc::ChannelSnapshot second_snapshot;
    NRPC_CHECK(authority.channel_snapshot(second_key, second_snapshot));
    NRPC_CHECK(second_snapshot.client_stored_credential ==
               second_fixture.client_credential);
    NRPC_CHECK(!second_snapshot.has_timestamp);

    const nrpc::ChannelKey missing_key{"MISSING$", 99};
    const nrpc::Authenticator arbitrary{hex_array<8>("0000000000000000"), timestamp_1};
    NRPC_CHECK_STATUS(authority.verify_authenticator(missing_key, arbitrary, timestamp_1),
                      nrpc::Status::ChannelNotFound);
}

void test_weak_challenges_are_blocked() {
    const ChannelFixture fixture = make_fixture();
    nrpc::SecureChannelAuthority authority(nrpc::CryptoCallbacks{});

    nrpc::HandshakeRequest request = make_handshake_request(fixture);
    request.client_challenge.fill(0);
    nrpc::HandshakeOutcome outcome = authority.complete_handshake(request);
    NRPC_CHECK_STATUS(outcome, nrpc::Status::WeakChallenge);
    NRPC_CHECK(!authority.contains_channel(fixture.channel));

    request = make_handshake_request(fixture);
    request.client_challenge.fill(0x5A);
    outcome = authority.complete_handshake(request);
    NRPC_CHECK_STATUS(outcome, nrpc::Status::WeakChallenge);
    NRPC_CHECK(!authority.contains_channel(fixture.channel));

    request = make_handshake_request(fixture);
    request.client_challenge = hex_array<8>("0102010201020102");
    outcome = authority.complete_handshake(request);
    NRPC_CHECK_STATUS(outcome, nrpc::Status::WeakChallenge);
    NRPC_CHECK(!authority.contains_channel(fixture.channel));

    request = make_handshake_request(fixture);
    request.server_challenge.fill(0);
    outcome = authority.complete_handshake(request);
    NRPC_CHECK_STATUS(outcome, nrpc::Status::WeakChallenge);
    NRPC_CHECK(!authority.contains_channel(fixture.channel));

    nrpc::ChallengePolicy permissive;
    permissive.reject_all_zero = false;
    permissive.minimum_distinct_bytes = 1;
    permissive.minimum_first_five_distinct = 1;
    NRPC_CHECK(nrpc::validate_challenge(request.client_challenge, permissive) ==
               nrpc::Status::Ok);
}

void test_negotiation_downgrade_is_blocked() {
    NRPC_CHECK(nrpc::validate_negotiate_flags(kLegalFlags, nrpc::NegotiationPolicy{}) ==
               nrpc::Status::Ok);
    NRPC_CHECK(nrpc::validate_negotiate_flags(
                   nrpc::negotiate_flags::kHardenedRequired,
                   nrpc::NegotiationPolicy{}) == nrpc::Status::Ok);

    const std::uint32_t downgraded_masks[] = {
        0x00000000u,
        nrpc::negotiate_flags::kStrongKey,
        nrpc::negotiate_flags::kAesSha2,
        nrpc::negotiate_flags::kSecureRpc,
        nrpc::negotiate_flags::kAesSha2 | nrpc::negotiate_flags::kStrongKey,
        nrpc::negotiate_flags::kAesSha2 | nrpc::negotiate_flags::kSecureRpc,
        nrpc::negotiate_flags::kStrongKey | nrpc::negotiate_flags::kSecureRpc,
        0x212fffffu};

    for (std::uint32_t flags : downgraded_masks) {
        NRPC_CHECK(nrpc::validate_negotiate_flags(flags, nrpc::NegotiationPolicy{}) ==
                   nrpc::Status::UnsupportedNegotiation);
    }

    const ChannelFixture fixture = make_fixture();
    nrpc::SecureChannelAuthority authority(nrpc::CryptoCallbacks{});
    for (std::uint32_t flags : downgraded_masks) {
        const nrpc::HandshakeOutcome outcome =
            authority.complete_handshake(make_handshake_request(fixture, flags));
        NRPC_CHECK_STATUS(outcome, nrpc::Status::UnsupportedNegotiation);
    }
    NRPC_CHECK(!authority.contains_channel(fixture.channel));

    const nrpc::HandshakeOutcome legal_without_crypto =
        authority.complete_handshake(make_handshake_request(fixture, kLegalFlags));
    NRPC_CHECK_STATUS(legal_without_crypto, nrpc::Status::CryptoCallbackMissing);
}

void test_timestamp_replay_fallback_and_wraparound() {
    const ChannelFixture fixture = make_fixture(nrpc::ChannelKey{"TIME$", 7});
    nrpc::SecurityPolicy policy;
    nrpc::SecureChannelAuthority authority(fixture.crypto, policy);
    NRPC_CHECK_STATUS(authority.complete_handshake(make_handshake_request(fixture)),
                      nrpc::Status::Ok);

    ChainClient client(&fixture.crypto, fixture.session_key, fixture.client_credential);
    const std::uint32_t t0 = 1000u;
    const nrpc::Authenticator auth0 = client.create(t0);
    NRPC_CHECK_STATUS(authority.verify_authenticator(fixture.channel, auth0, t0),
                      nrpc::Status::Ok);
    client.accept(auth0);

    const std::uint32_t t1 = 1001u;
    const nrpc::Authenticator auth1 = client.create(t1);
    NRPC_CHECK_STATUS(authority.verify_authenticator(fixture.channel, auth1, t1),
                      nrpc::Status::Ok);
    client.accept(auth1);

    NRPC_CHECK_STATUS(authority.verify_authenticator(fixture.channel, auth0, t1),
                      nrpc::Status::TimestampReplayed);
    NRPC_CHECK_STATUS(authority.verify_authenticator(fixture.channel, auth1, t1),
                      nrpc::Status::TimestampReplayed);

    const nrpc::Authenticator stale_timestamp{auth1.credential, t1 - 1};
    NRPC_CHECK_STATUS(authority.verify_authenticator(fixture.channel, stale_timestamp, t1),
                      nrpc::Status::TimestampReplayed);

    const nrpc::Authenticator outside_window{auth1.credential, t1 + 100000u};
    NRPC_CHECK_STATUS(
        authority.verify_authenticator(fixture.channel, outside_window, t1),
        nrpc::Status::TimestampOutsideWindow);

    nrpc::ChannelSnapshot snapshot;
    NRPC_CHECK(authority.channel_snapshot(fixture.channel, snapshot));
    NRPC_CHECK(snapshot.client_stored_credential == auth1.credential);
    NRPC_CHECK(snapshot.last_timestamp == t1);
    NRPC_CHECK(snapshot.accepted_authenticators == 2);

    const nrpc::ChannelKey wrap_key{"WRAP$", 8};
    const ChannelFixture wrap_fixture = make_fixture(wrap_key);
    NRPC_CHECK_STATUS(authority.complete_handshake(make_handshake_request(wrap_fixture)),
                      nrpc::Status::Ok);
    ChainClient wrap_client(&wrap_fixture.crypto, wrap_fixture.session_key,
                            wrap_fixture.client_credential);

    const std::uint32_t old_time = 0xFFFFFFF0u;
    const nrpc::Authenticator wrap_old = wrap_client.create(old_time);
    NRPC_CHECK_STATUS(authority.verify_authenticator(wrap_key, wrap_old, old_time),
                      nrpc::Status::Ok);
    wrap_client.accept(wrap_old);

    const std::uint32_t wrapped_time = 16u;
    const nrpc::Authenticator wrap_new = wrap_client.create(wrapped_time);
    NRPC_CHECK_STATUS(authority.verify_authenticator(wrap_key, wrap_new, wrapped_time),
                      nrpc::Status::Ok);
    NRPC_CHECK(authority.channel_snapshot(wrap_key, snapshot));
    NRPC_CHECK(snapshot.last_timestamp == wrapped_time);
    NRPC_CHECK(snapshot.client_stored_credential == wrap_new.credential);

    NRPC_CHECK_STATUS(authority.verify_authenticator(wrap_key, wrap_old, wrapped_time),
                      nrpc::Status::TimestampReplayed);
    NRPC_CHECK(authority.channel_snapshot(wrap_key, snapshot));
    NRPC_CHECK(snapshot.last_timestamp == wrapped_time);
    NRPC_CHECK(snapshot.client_stored_credential == wrap_new.credential);
}

void test_failed_authentication_does_not_pollute_chain() {
    const ChannelFixture fixture = make_fixture(nrpc::ChannelKey{"CHAIN$", 3});
    nrpc::SecureChannelAuthority authority(fixture.crypto);
    NRPC_CHECK_STATUS(authority.complete_handshake(make_handshake_request(fixture)),
                      nrpc::Status::Ok);

    ChainClient client(&fixture.crypto, fixture.session_key, fixture.client_credential);
    const std::uint32_t t0 = 2000u;
    const nrpc::Authenticator auth0 = client.create(t0);
    NRPC_CHECK_STATUS(authority.verify_authenticator(fixture.channel, auth0, t0),
                      nrpc::Status::Ok);
    client.accept(auth0);

    const std::uint32_t t1 = t0 + 1;
    const nrpc::Authenticator valid_next = client.create(t1);
    nrpc::Authenticator corrupted = valid_next;
    corrupted.credential[0] = static_cast<std::uint8_t>(corrupted.credential[0] ^ 0x01);

    NRPC_CHECK_STATUS(authority.verify_authenticator(fixture.channel, corrupted, t1),
                      nrpc::Status::CredentialMismatch);

    nrpc::ChannelSnapshot snapshot;
    NRPC_CHECK(authority.channel_snapshot(fixture.channel, snapshot));
    NRPC_CHECK(snapshot.client_stored_credential == auth0.credential);
    NRPC_CHECK(snapshot.last_timestamp == t0);
    NRPC_CHECK(snapshot.accepted_authenticators == 1);

    NRPC_CHECK_STATUS(authority.verify_authenticator(fixture.channel, valid_next, t1),
                      nrpc::Status::Ok);
    NRPC_CHECK(authority.channel_snapshot(fixture.channel, snapshot));
    NRPC_CHECK(snapshot.client_stored_credential == valid_next.credential);
    NRPC_CHECK(snapshot.last_timestamp == t1);
    NRPC_CHECK(snapshot.accepted_authenticators == 2);
}

void test_concurrent_duplicate_authenticator_has_one_winner() {
    const ChannelFixture fixture = make_fixture(nrpc::ChannelKey{"RACE$", 5});
    nrpc::SecureChannelAuthority authority(fixture.crypto);
    NRPC_CHECK_STATUS(authority.complete_handshake(make_handshake_request(fixture)),
                      nrpc::Status::Ok);

    ChainClient client(&fixture.crypto, fixture.session_key, fixture.client_credential);
    const std::uint32_t timestamp = 9000u;
    const nrpc::Authenticator authenticator = client.create(timestamp);

    constexpr std::size_t thread_count = 16;
    std::vector<nrpc::Status> statuses(thread_count, nrpc::Status::InternalError);
    std::vector<std::thread> threads;
    threads.reserve(thread_count);
    for (std::size_t index = 0; index < thread_count; ++index) {
        threads.emplace_back([&, index]() {
            statuses[index] =
                authority.verify_authenticator(fixture.channel, authenticator, timestamp).status;
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }

    std::size_t accepted = 0;
    std::size_t replayed = 0;
    for (nrpc::Status status : statuses) {
        if (status == nrpc::Status::Ok) {
            ++accepted;
        } else if (status == nrpc::Status::TimestampReplayed) {
            ++replayed;
        } else {
            NRPC_CHECK(false);
            std::cerr << "unexpected concurrent status: " << nrpc::status_message(status)
                      << '\n';
        }
    }
    NRPC_CHECK(accepted == 1);
    NRPC_CHECK(replayed == thread_count - 1);

    nrpc::ChannelSnapshot snapshot;
    NRPC_CHECK(authority.channel_snapshot(fixture.channel, snapshot));
    NRPC_CHECK(snapshot.client_stored_credential == authenticator.credential);
    NRPC_CHECK(snapshot.last_timestamp == timestamp);
    NRPC_CHECK(snapshot.accepted_authenticators == 1);
}

}  // namespace

int main() {
    test_wire_codec();
    test_reference_crypto_vectors();
    test_legal_handshake_and_chain_update();
    test_weak_challenges_are_blocked();
    test_negotiation_downgrade_is_blocked();
    test_timestamp_replay_fallback_and_wraparound();
    test_failed_authentication_does_not_pollute_chain();
    test_concurrent_duplicate_authenticator_has_one_winner();

    if (g_failures == 0) {
        std::cout << "All NRPC secure-channel tests passed\n";
        return 0;
    }
    std::cerr << g_failures << " NRPC test check(s) failed\n";
    return 1;
}
