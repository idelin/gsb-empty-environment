#include <array>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>

#include "dlms/auth.hpp"

namespace {

using dlms::auth::Aare;
using dlms::auth::Aarq;
using dlms::auth::AcceptedProtectedFrame;
using dlms::auth::Bytes;
using dlms::auth::Direction;
using dlms::auth::ErrorCode;
using dlms::auth::FrameAdmission;
using dlms::auth::FileInvocationCounterStore;
using dlms::auth::GcmOpenRequest;
using dlms::auth::GmacRequest;
using dlms::auth::HlsGmacSession;
using dlms::auth::InvocationCounterKey;
using dlms::auth::InvocationCounterStore;
using dlms::auth::MemoryInvocationCounterStore;
using dlms::auth::Oid;
using dlms::auth::Result;
using dlms::auth::SecurityControl;
using dlms::auth::SecuritySuite;
using dlms::auth::SessionConfig;
using dlms::auth::SessionRole;
using dlms::auth::Status;
using dlms::auth::SystemTitle;
using dlms::auth::Tag12;

int failures = 0;

void check(bool condition, const std::string& expression, int line) {
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        ++failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void check_status(const Status& status, int line) {
    if (!status) {
        std::cerr << "FAIL line " << line << ": unexpected error "
                  << static_cast<int>(status.code) << " " << status.message << '\n';
        ++failures;
    }
}

#define CHECK_OK(expr) check_status((expr), __LINE__)

template <typename T>
const T& require_result(const Result<T>& result, int line) {
    if (!result) {
        std::cerr << "FAIL line " << line << ": unexpected result error "
                  << static_cast<int>(result.status.code) << " "
                  << result.status.message << '\n';
        ++failures;
        static T fallback{};
        return fallback;
    }
    return result.value;
}

#define REQUIRE(expr) require_result((expr), __LINE__)

SystemTitle title(std::uint8_t prefix) {
    SystemTitle result;
    for (std::size_t i = 0; i < result.bytes.size(); ++i) {
        result.bytes[i] = static_cast<std::uint8_t>(prefix + i);
    }
    return result;
}

Bytes bytes_from_hex(const std::string& hex) {
    Bytes output;
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        output.push_back(static_cast<std::uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
    }
    return output;
}

std::uint8_t mix_byte(std::uint64_t state, std::uint8_t byte) {
    state ^= byte;
    state *= 1099511628211ULL;
    state ^= state >> 32;
    return static_cast<std::uint8_t>(state >> 24);
}

std::uint64_t mix_u64(std::uint64_t state, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        state = (state ^ static_cast<std::uint8_t>(value & 0xFF)) * 1099511628211ULL;
        value >>= 8;
    }
    return state;
}

Tag12 test_tag(const Bytes& key, const Bytes& material, std::uint64_t domain) {
    std::uint64_t state = 1469598103934665603ULL;
    state = mix_u64(state, domain);
    for (std::uint8_t byte : key) {
        state = (state ^ byte) * 1099511628211ULL;
    }
    for (std::uint8_t byte : material) {
        state = (state ^ byte) * 1099511628211ULL;
    }
    state ^= state >> 32;

    Tag12 output{};
    for (std::size_t i = 0; i < output.size(); ++i) {
        state = mix_u64(state, i);
        output[i] = mix_byte(state, static_cast<std::uint8_t>(i));
    }
    return output;
}

Bytes stream_bytes(const Bytes& key, const Bytes& iv, std::size_t length) {
    Bytes output;
    output.reserve(length);
    std::uint64_t state = 0x9E3779B97F4A7C15ULL;
    state = mix_u64(state, key.size());
    for (std::uint8_t byte : key) {
        state = mix_byte(state, byte);
    }
    for (std::uint8_t byte : iv) {
        state = mix_byte(state, byte);
    }
    for (std::size_t i = 0; i < length; ++i) {
        state = mix_u64(state, i);
        output.push_back(static_cast<std::uint8_t>(state >> 56));
    }
    return output;
}

Bytes xor_stream(const Bytes& key, const Bytes& iv, const Bytes& input) {
    Bytes output = input;
    Bytes stream = stream_bytes(key, iv, input.size());
    for (std::size_t i = 0; i < output.size(); ++i) {
        output[i] ^= stream[i];
    }
    return output;
}

Tag12 frame_tag(const Bytes& key, const Bytes& iv, const Bytes& aad,
                const Bytes& protected_payload) {
    Bytes material = iv;
    material.insert(material.end(), aad.begin(), aad.end());
    material.insert(material.end(), protected_payload.begin(), protected_payload.end());
    return test_tag(key, material, 2);
}

Tag12 proof_tag(const Bytes& key, const Bytes& input) {
    return test_tag(key, input, 1);
}

bool open_gcm(const GcmOpenRequest& request, Bytes& plaintext) {
    const Tag12 expected =
        frame_tag(request.encryption_key, request.iv, request.aad, request.ciphertext);
    if (!dlms::auth::constant_time_equal(expected.data(), request.authentication_tag.data(),
                                        expected.size())) {
        return false;
    }
    if (request.encrypted) {
        plaintext = xor_stream(request.encryption_key, request.iv, request.ciphertext);
    } else {
        plaintext = request.ciphertext;
    }
    return true;
}

bool compute_gmac(const GmacRequest& request, Tag12& tag) {
    tag = proof_tag(request.authentication_key, request.input);
    return true;
}

const Bytes kEncryptionKey = bytes_from_hex("000102030405060708090a0b0c0d0e0f");
const Bytes kAuthenticationKey =
    bytes_from_hex("d0d1d2d3d4d5d6d7d8d9dadbdcdddedf");
const SystemTitle kClientTitle = title(0x10);
const SystemTitle kServerTitle = title(0x30);

SessionConfig make_config(SessionRole role,
                          std::shared_ptr<dlms::auth::InvocationCounterStore> store) {
    SessionConfig config;
    config.role = role;
    config.client_system_title = kClientTitle;
    config.server_system_title = kServerTitle;
    config.suite = SecuritySuite::Suite0;
    config.encryption_key = kEncryptionKey;
    config.authentication_key = kAuthenticationKey;
    config.open_gcm = open_gcm;
    config.compute_gmac = compute_gmac;
    config.counter_store = std::move(store);
    config.security_policy.require_authentication = true;
    config.security_policy.require_encryption = true;
    return config;
}

Bytes make_protected_apdu(std::uint8_t outer_tag, Direction direction,
                          SecurityControl control,
                          std::uint32_t invocation_counter,
                          const Bytes& plaintext) {
    SystemTitle sender =
        direction == Direction::ClientToServer ? kClientTitle : kServerTitle;
    Bytes iv = dlms::auth::build_gcm_iv(sender, invocation_counter);
    Bytes aad = dlms::auth::build_gcm_aad(
        dlms::auth::encode_security_control(control), kAuthenticationKey);
    Bytes protected_payload =
        control.encrypted ? xor_stream(kEncryptionKey, iv, plaintext) : plaintext;
    Tag12 tag = frame_tag(kEncryptionKey, iv, aad, protected_payload);
    return dlms::auth::build_protected_frame(
        outer_tag, control, invocation_counter, protected_payload, tag);
}

Bytes make_protected_action(Direction direction, SecurityControl control,
                            std::uint32_t invocation_counter,
                            const Bytes& plaintext) {
    return make_protected_apdu(dlms::auth::glo_action_request_tag, direction,
                               control, invocation_counter, plaintext);
}

void complete_four_step(HlsGmacSession& client, HlsGmacSession& server,
                        std::uint32_t pass3_ic, std::uint32_t pass4_ic,
                        const Bytes& cto_s = bytes_from_hex("0102030405060708090a0b0c"),
                        const Bytes& sto_c = bytes_from_hex("1112131415161718191a1b1c")) {
    auto aarq = client.create_client_aarq(cto_s);
    CHECK_OK(aarq.status);
    if (!aarq) {
        return;
    }

    auto aare = server.accept_client_aarq(require_result(aarq, __LINE__), sto_c);
    CHECK_OK(aare.status);
    if (!aare) {
        return;
    }

    CHECK_OK(client.accept_server_aare(require_result(aare, __LINE__)).status);
    auto client_proof =
        client.create_client_pass3(0x30, pass3_ic);
    CHECK_OK(client_proof.status);
    if (!client_proof) {
        return;
    }
    CHECK_OK(server.accept_client_pass3(require_result(client_proof, __LINE__), 0x30,
                                        pass3_ic));

    auto server_proof = server.create_server_pass4(0x30, pass4_ic);
    CHECK_OK(server_proof.status);
    if (!server_proof) {
        return;
    }
    CHECK_OK(client.accept_server_pass4(require_result(server_proof, __LINE__), 0x30,
                                        pass4_ic));

    CHECK(client.is_authenticated());
    CHECK(server.is_authenticated());
    CHECK(client.both_proofs_verified());
    CHECK(server.both_proofs_verified());
}

void test_ber_and_association_validation() {
    Oid oid = dlms::auth::ln_referencing_with_ciphering_oid();
    Bytes encoded = dlms::auth::encode_oid_content(oid);
    auto decoded = dlms::auth::decode_oid_content(encoded);
    CHECK_OK(decoded.status);
    CHECK(decoded && decoded.value == oid);

    Aarq aarq;
    aarq.application_context = oid;
    aarq.mechanism_name = dlms::auth::hls_gmac_mechanism_oid();
    aarq.sender_system_title = kClientTitle;
    aarq.receiver_system_title = kServerTitle;
    aarq.cto_s = bytes_from_hex("000102030405060708090a0b0c0d0e0f");

    Bytes wire = dlms::auth::build_aarq(aarq);
    auto parsed = dlms::auth::parse_aarq(wire);
    CHECK_OK(parsed.status);
    if (parsed) {
        CHECK(parsed->application_context == oid);
        CHECK(parsed->mechanism_name == dlms::auth::hls_gmac_mechanism_oid());
        CHECK(parsed->sender_system_title == kClientTitle);
        CHECK(parsed->receiver_system_title == kServerTitle);
        CHECK(parsed->cto_s == aarq.cto_s);
    }

    Aare aare;
    aare.application_context = oid;
    aare.mechanism_name = dlms::auth::hls_gmac_mechanism_oid();
    aare.sender_system_title = kServerTitle;
    aare.receiver_system_title = kClientTitle;
    aare.sto_c = bytes_from_hex("202122232425262728292a2b");
    Bytes aare_wire = dlms::auth::build_aare(aare);
    auto parsed_aare = dlms::auth::parse_aare(aare_wire);
    CHECK_OK(parsed_aare.status);
    if (parsed_aare) {
        CHECK(parsed_aare->sender_system_title == kServerTitle);
        CHECK(parsed_aare->receiver_system_title == kClientTitle);
        CHECK(parsed_aare->sto_c == aare.sto_c);
        CHECK(parsed_aare->source_diagnostic == 0x0E);
    }

    // A long-form BER length for a short value must be rejected.
    Bytes noncanonical;
    noncanonical.push_back(0x60);
    noncanonical.push_back(0x81);
    noncanonical.push_back(0x00);
    auto noncanonical_parse = dlms::auth::parse_ber_element(noncanonical);
    CHECK(!noncanonical_parse);
    if (!noncanonical_parse) {
        CHECK(noncanonical_parse.status.code == ErrorCode::NonCanonicalBerLength ||
              noncanonical_parse.status.code == ErrorCode::TruncatedData);
    }

    // A weak four-byte CtoS must never be accepted.
    Aarq weak = aarq;
    weak.cto_s = bytes_from_hex("01020304");
    auto weak_result = dlms::auth::parse_aarq(dlms::auth::build_aarq(weak));
    CHECK(!weak_result);
    if (!weak_result) {
        CHECK(weak_result.status.code == ErrorCode::ChallengeTooShort);
    }

    // Plaintext LN context is an explicit downgrade.
    Aarq downgrade = aarq;
    downgrade.application_context = dlms::auth::ln_referencing_oid();
    auto downgrade_result =
        dlms::auth::parse_aarq(dlms::auth::build_aarq(downgrade));
    CHECK(!downgrade_result);
    if (!downgrade_result) {
        CHECK(downgrade_result.status.code == ErrorCode::PlaintextContextDowngrade);
    }

    // A non-Mechanism-5 mechanism must be rejected.
    Aarq wrong_mechanism = aarq;
    wrong_mechanism.mechanism_name = Oid{{2, 16, 756, 5, 8, 2, 2}};
    auto wrong_mechanism_result =
        dlms::auth::parse_aarq(dlms::auth::build_aarq(wrong_mechanism));
    CHECK(!wrong_mechanism_result);
    if (!wrong_mechanism_result) {
        CHECK(wrong_mechanism_result.status.code == ErrorCode::WrongMechanism);
    }
}

void test_complete_four_step_and_data_access() {
    auto store = std::make_shared<MemoryInvocationCounterStore>();
    HlsGmacSession client(make_config(SessionRole::Client, store));
    HlsGmacSession server(make_config(SessionRole::Server, store));
    CHECK_OK(client.configuration_status());
    CHECK_OK(server.configuration_status());

    complete_four_step(client, server, 1, 1);

    SecurityControl control;
    control.authenticated = true;
    control.encrypted = true;
    control.suite = SecuritySuite::Suite0;

    Bytes action_plaintext = bytes_from_hex("c301000f0000280000ff0100");
    Bytes action = make_protected_action(
        Direction::ClientToServer, control, 2, action_plaintext);
    auto accepted =
        server.accept_protected_frame(action, Direction::ClientToServer);
    CHECK_OK(accepted.status);
    if (accepted) {
        CHECK(accepted->service == dlms::auth::ProtectedServiceClass::ActionRequest);
        CHECK(accepted->plaintext == action_plaintext);
        CHECK(accepted->invocation_counter == 2);
    }
}

void test_plaintext_downgrade_and_unauthorized_action() {
    auto store = std::make_shared<MemoryInvocationCounterStore>();
    HlsGmacSession client(make_config(SessionRole::Client, store));
    HlsGmacSession server(make_config(SessionRole::Server, store));

    auto aarq = client.create_client_aarq(
        bytes_from_hex("0102030405060708090a0b0c"));
    CHECK_OK(aarq.status);
    if (!aarq) {
        return;
    }
    auto aare = server.accept_client_aarq(
        require_result(aarq, __LINE__), bytes_from_hex("1112131415161718191a1b1c"));
    CHECK_OK(aare.status);
    if (!aare) {
        return;
    }
    CHECK_OK(client.accept_server_aare(require_result(aare, __LINE__)).status);

    SecurityControl control;
    control.authenticated = true;
    control.encrypted = true;
    control.suite = SecuritySuite::Suite0;

    // Cryptographically valid action frame, but authentication is incomplete.
    Bytes early_action = make_protected_action(
        Direction::ClientToServer, control, 50, bytes_from_hex("c301000f0000280000ff0100"));
    auto early = server.accept_protected_frame(early_action,
                                               Direction::ClientToServer);
    CHECK(!early);
    if (!early) {
        CHECK(early.status.code == ErrorCode::ServiceNotAllowedBeforeAuthentication);
    }

    Bytes early_set = make_protected_apdu(
        dlms::auth::glo_set_request_tag, Direction::ClientToServer, control, 52,
        bytes_from_hex("c1000f0000280000ff"));
    auto early_set_result =
        server.accept_protected_frame(early_set, Direction::ClientToServer);
    CHECK(!early_set_result);
    if (!early_set_result) {
        CHECK(early_set_result.status.code ==
              ErrorCode::ServiceNotAllowedBeforeAuthentication);
    }

    // A policy that requires encrypted + authenticated frames rejects 0x10.
    control.encrypted = false;
    Bytes downgrade = make_protected_action(
        Direction::ClientToServer, control, 51, bytes_from_hex("c301000f0000280000ff0100"));
    auto rejected = server.accept_protected_frame(downgrade,
                                                  Direction::ClientToServer);
    CHECK(!rejected);
    if (!rejected) {
        CHECK(rejected.status.code == ErrorCode::SecurityPolicyViolation);
    }

    // Finish the remaining passes. The rejected frame must not have consumed IC 50.
    auto client_proof = client.create_client_pass3(0x30, 1);
    CHECK_OK(client_proof.status);
    if (!client_proof) {
        return;
    }
    CHECK_OK(server.accept_client_pass3(require_result(client_proof, __LINE__), 0x30, 1));
    auto server_proof = server.create_server_pass4(0x30, 1);
    CHECK_OK(server_proof.status);
    if (!server_proof) {
        return;
    }
    CHECK_OK(client.accept_server_pass4(require_result(server_proof, __LINE__), 0x30, 1));
    CHECK(server.is_authenticated());

    control.encrypted = true;
    Bytes authorized = make_protected_action(
        Direction::ClientToServer, control, 50, bytes_from_hex("c301000f0000280000ff0100"));
    auto accepted =
        server.accept_protected_frame(authorized, Direction::ClientToServer);
    CHECK_OK(accepted.status);
}

void test_forged_pass3_blocks_data_access() {
    auto store = std::make_shared<MemoryInvocationCounterStore>();
    HlsGmacSession client(make_config(SessionRole::Client, store));
    HlsGmacSession server(make_config(SessionRole::Server, store));

    auto aarq = client.create_client_aarq(
        bytes_from_hex("0102030405060708090a0b0c"));
    CHECK_OK(aarq.status);
    if (!aarq) {
        return;
    }
    auto aare = server.accept_client_aarq(
        require_result(aarq, __LINE__), bytes_from_hex("1112131415161718191a1b1c"));
    CHECK_OK(aare.status);
    if (!aare) {
        return;
    }
    CHECK_OK(client.accept_server_aare(require_result(aare, __LINE__)).status);

    auto proof = client.create_client_pass3(0x30, 1);
    CHECK_OK(proof.status);
    if (!proof) {
        return;
    }
    Tag12 forged = proof.value;
    forged[0] ^= 0x80;
    Status forged_status = server.accept_client_pass3(forged, 0x30, 1);
    CHECK(!forged_status);
    if (!forged_status) {
        CHECK(forged_status.code == ErrorCode::ProofMismatch);
    }
    CHECK(server.phase() == dlms::auth::SessionPhase::Failed);
    CHECK(!server.is_authenticated());

    SecurityControl control;
    control.authenticated = true;
    control.encrypted = true;
    control.suite = SecuritySuite::Suite0;
    Bytes action = make_protected_action(
        Direction::ClientToServer, control, 2, bytes_from_hex("c301000f0000280000ff0100"));
    auto blocked =
        server.accept_protected_frame(action, Direction::ClientToServer);
    CHECK(!blocked);
    if (!blocked) {
        CHECK(blocked.status.code == ErrorCode::InvalidState);
    }
}

void test_ic_replay_rollback_saturation_and_persistence() {
    InvocationCounterKey key;
    key.sender_system_title = kClientTitle;
    key.receiver_system_title = kServerTitle;
    key.suite = SecuritySuite::Suite0;

    auto store = std::make_shared<MemoryInvocationCounterStore>();
    CHECK_OK(dlms::auth::check_and_commit_invocation_counter(*store, key, 10));

    std::optional<std::uint32_t> last;
    Status duplicate = dlms::auth::check_invocation_counter(*store, key, 10, last);
    CHECK(!duplicate);
    if (!duplicate) {
        CHECK(duplicate.code == ErrorCode::ReplayDetected);
    }

    Status rollback = dlms::auth::check_invocation_counter(*store, key, 9, last);
    CHECK(!rollback);
    if (!rollback) {
        CHECK(rollback.code == ErrorCode::ReplayDetected);
    }

    Status saturation =
        dlms::auth::check_invocation_counter(*store, key, UINT32_MAX, last);
    CHECK(!saturation);
    if (!saturation) {
        CHECK(saturation.code == ErrorCode::InvocationCounterExhausted);
    }

    CHECK_OK(dlms::auth::check_and_commit_invocation_counter(*store, key, 0xFFFFFFFEU));
    Status wrap = dlms::auth::check_invocation_counter(*store, key, UINT32_MAX, last);
    CHECK(!wrap);
    if (!wrap) {
        CHECK(wrap.code == ErrorCode::InvocationCounterExhausted);
    }

    auto second_store = std::make_shared<MemoryInvocationCounterStore>();
    CHECK_OK(dlms::auth::check_and_commit_invocation_counter(*second_store, key, 7));

    // Shared store = persistence across new sessions/process objects.
    HlsGmacSession client(make_config(SessionRole::Client, second_store));
    HlsGmacSession server(make_config(SessionRole::Server, second_store));
    complete_four_step(client, server, 8, 8);

    SecurityControl control;
    control.authenticated = true;
    control.encrypted = true;
    control.suite = SecuritySuite::Suite0;

    Bytes action = make_protected_action(
        Direction::ClientToServer, control, 20, bytes_from_hex("c301000f0000280000ff0100"));
    CHECK_OK(server.accept_protected_frame(action, Direction::ClientToServer).status);

    auto replay = server.accept_protected_frame(action, Direction::ClientToServer);
    CHECK(!replay);
    if (!replay) {
        CHECK(replay.status.code == ErrorCode::ReplayDetected);
    }

    Bytes lower = make_protected_action(
        Direction::ClientToServer, control, 19, bytes_from_hex("c301000f0000280000ff0100"));
    auto lower_result =
        server.accept_protected_frame(lower, Direction::ClientToServer);
    CHECK(!lower_result);
    if (!lower_result) {
        CHECK(lower_result.status.code == ErrorCode::ReplayDetected);
    }

    Bytes exhausted = make_protected_action(
        Direction::ClientToServer, control, UINT32_MAX,
        bytes_from_hex("c301000f0000280000ff0100"));
    auto exhausted_result =
        server.accept_protected_frame(exhausted, Direction::ClientToServer);
    CHECK(!exhausted_result);
    if (!exhausted_result) {
        CHECK(exhausted_result.status.code == ErrorCode::InvocationCounterExhausted);
    }
}

void test_suite_mismatch_and_malformed_security_header() {
    auto store = std::make_shared<MemoryInvocationCounterStore>();
    HlsGmacSession client(make_config(SessionRole::Client, store));
    HlsGmacSession server(make_config(SessionRole::Server, store));
    complete_four_step(client, server, 1, 1);

    SecurityControl suite1;
    suite1.authenticated = true;
    suite1.encrypted = true;
    suite1.suite = SecuritySuite::Suite1;
    Bytes suite1_frame = make_protected_action(
        Direction::ClientToServer, suite1, 2, bytes_from_hex("c301000f0000280000ff0100"));
    auto suite_mismatch =
        server.accept_protected_frame(suite1_frame, Direction::ClientToServer);
    CHECK(!suite_mismatch);
    if (!suite_mismatch) {
        CHECK(suite_mismatch.status.code == ErrorCode::SecuritySuiteMismatch);
    }

    auto short_frame = dlms::auth::parse_protected_frame(
        bytes_from_hex("cb300000000100"));
    CHECK(!short_frame);
    if (!short_frame) {
        CHECK(short_frame.status.code == ErrorCode::MalformedProtectedFrame);
    }

    auto suite = dlms::auth::decode_security_control(0x33);
    CHECK(!suite);
    if (!suite) {
        CHECK(suite.status.code == ErrorCode::UnsupportedSecuritySuite);
    }
}

void test_receiver_title_validation() {
    Aarq aarq;
    aarq.application_context = dlms::auth::ln_referencing_with_ciphering_oid();
    aarq.mechanism_name = dlms::auth::hls_gmac_mechanism_oid();
    aarq.sender_system_title = kClientTitle;
    aarq.receiver_system_title = title(0x50);
    aarq.cto_s = bytes_from_hex("0102030405060708090a0b0c");

    auto store = std::make_shared<MemoryInvocationCounterStore>();
    HlsGmacSession server(make_config(SessionRole::Server, store));
    auto result = server.accept_client_aarq(
        dlms::auth::build_aarq(aarq), bytes_from_hex("1112131415161718191a1b1c"));
    CHECK(!result);
    if (!result) {
        CHECK(result.status.code == ErrorCode::BadSystemTitle);
    }
}

void test_file_backed_ic_persistence() {
    const char* temp_directory = std::getenv("TMPDIR");
    if (temp_directory == nullptr || *temp_directory == '\0') {
        std::cerr << "SKIP file-backed IC test: TMPDIR is not set\n";
        return;
    }

    const std::string path =
        std::string(temp_directory) + "/dlms_auth_ic_persistence_test.dat";
    std::remove(path.c_str());
    std::remove((path + ".tmp").c_str());

    InvocationCounterKey key;
    key.sender_system_title = kClientTitle;
    key.receiver_system_title = kServerTitle;
    key.suite = SecuritySuite::Suite0;

    {
        FileInvocationCounterStore store(path);
        CHECK_OK(store.save(key, 100));
    }
    {
        FileInvocationCounterStore store(path);
        auto loaded = store.load(key);
        CHECK_OK(loaded.status);
        CHECK(loaded && loaded->has_value() && loaded->value() == 100);
        Status rollback = store.save(key, 99);
        CHECK(!rollback);
        if (!rollback) {
            CHECK(rollback.code == ErrorCode::ReplayDetected);
        }
        CHECK_OK(store.save(key, 101));
    }
    {
        FileInvocationCounterStore store(path);
        auto loaded = store.load(key);
        CHECK_OK(loaded.status);
        CHECK(loaded && loaded->has_value() && loaded->value() == 101);
    }
    std::remove(path.c_str());
}

}  // namespace

int main() {
    test_ber_and_association_validation();
    test_complete_four_step_and_data_access();
    test_plaintext_downgrade_and_unauthorized_action();
    test_forged_pass3_blocks_data_access();
    test_ic_replay_rollback_saturation_and_persistence();
    test_suite_mismatch_and_malformed_security_header();
    test_receiver_title_validation();
    test_file_backed_ic_persistence();

    if (failures != 0) {
        std::cerr << failures << " test assertion(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "All DLMS/COSEM HLS-GMAC authentication tests passed\n";
    return EXIT_SUCCESS;
}
