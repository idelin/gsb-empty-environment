#include "arinc823/ams823.hpp"

#include <iostream>
#include <string>
#include <vector>

using namespace arinc823;

namespace {

struct TestEntry {
    const char* name;
    void (*function)();
};

std::vector<TestEntry> g_tests;
int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                 \
    do {                                                                                \
        ++g_checks;                                                                     \
        if (!(condition)) {                                                            \
            ++g_failures;                                                               \
            std::cerr << "CHECK failed at " << __FILE__ << ':' << __LINE__ << ": "       \
                      << #condition << '\n';                                            \
        }                                                                               \
    } while (0)

#define REQUIRE(condition)                                                              \
    do {                                                                                \
        ++g_checks;                                                                     \
        if (!(condition)) {                                                            \
            ++g_failures;                                                               \
            std::cerr << "REQUIRE failed at " << __FILE__ << ':' << __LINE__ << ": "    \
                      << #condition << '\n';                                            \
            return;                                                                     \
        }                                                                               \
    } while (0)

#define AMSTEST(name)                                                                   \
    static void name();                                                                \
    namespace {                                                                        \
    struct Registration_##name {                                                       \
        Registration_##name() { g_tests.push_back({#name, name}); }                    \
    } registration_##name;                                                             \
    }                                                                                  \
    static void name()

Bytes bytes_from_string(const std::string& value) {
    return Bytes(value.begin(), value.end());
}

std::string string_from_bytes(const Bytes& value) {
    return std::string(reinterpret_cast<const char*>(value.data()), value.size());
}

int hex_value(char character) {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}

Bytes from_hex(const std::string& hexadecimal) {
    Bytes result;
    for (std::size_t index = 0; index + 1 < hexadecimal.size(); index += 2) {
        const int high = hex_value(hexadecimal[index]);
        const int low = hex_value(hexadecimal[index + 1]);
        if (high < 0 || low < 0) return {};
        result.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return result;
}

Bytes test_signature(const std::string& signer_id, const Bytes& transcript) {
    Bytes material = bytes_from_string(
        "AMS823-TEST-HOST-ASYMMETRIC-CALLBACK-V1:" + signer_id + ":");
    material.insert(material.end(), transcript.begin(), transcript.end());
    return sha256(material);
}

bool test_verify_signature(const std::string& signer_id,
                           const Bytes& transcript, const Bytes& signature) {
    return constant_time_equal(signature,
                               test_signature(signer_id, transcript));
}

SignatureCallbacks make_test_signatures() {
    SignatureCallbacks callbacks;
    callbacks.sign = [](const std::string& signer_id, const Bytes& transcript) {
        return test_signature(signer_id, transcript);
    };
    callbacks.verify = [](const std::string& signer_id, const Bytes& transcript,
                          const Bytes& signature) {
        return test_verify_signature(signer_id, transcript, signature);
    };
    return callbacks;
}

AmsConfig make_test_config(std::uint32_t rekey_at_count,
                           std::uint32_t max_failures_per_window) {
    AmsConfig config;
    config.provisioned_secret.resize(32);
    for (std::size_t index = 0; index < config.provisioned_secret.size(); ++index) {
        config.provisioned_secret[index] =
            static_cast<std::uint8_t>(0x20u + index);
    }
    config.clock_skew_ms = 120000;
    config.replay_window = 32;
    config.rekey_at_count = rekey_at_count;
    config.failure_window_ms = 1000;
    config.max_failures_per_window = max_failures_per_window;
    return config;
}

struct TestHarness {
    AmsConfig config;
    PolicyTable policy;
    SignatureCallbacks signatures;
    std::int64_t now_ms = 1700000000000LL;
    EntityIds ids{"AC-TEST-01", "GND-01", "POL-A"};
    std::unique_ptr<AmsEndpoint> air;
    std::unique_ptr<AmsEndpoint> ground;

    TestHarness(std::uint32_t rekey_at_count = kDefaultRekeyAtCount,
                std::uint32_t max_failures_per_window = 12,
                PolicyTable table = PolicyTable(ProtectMode::MacOnly))
        : config(make_test_config(rekey_at_count, max_failures_per_window)),
          policy(std::move(table)),
          signatures(make_test_signatures()) {
        policy.add_rule("GND-01", "POL-A", "maintenance-command",
                        ProtectMode::EncryptMac);
        air = std::make_unique<AmsEndpoint>(
            config, Role::Aircraft, ids, policy, signatures,
            [this]() -> std::int64_t { return now_ms; });
        ground = std::make_unique<AmsEndpoint>(
            config, Role::Ground, ids, policy, signatures,
            [this]() -> std::int64_t { return now_ms; });
    }

    AmsIncoming establish() {
        AmsResult<Bytes> initialization = air->start_handshake();
        CHECK(initialization.ok);
        AmsIncoming response = ground->process(initialization.value);
        CHECK(response.status.ok);
        AmsIncoming completion = air->process(response.response);
        CHECK(completion.status.ok);
        CHECK(air->established());
        CHECK(ground->established());
        return completion;
    }
};

Bytes forged_error_frame(const EntityIds& ids, std::int64_t now_ms,
                         Direction direction) {
    AmsHeader header;
    header.type = MsgType::Err;
    header.mode = ProtectMode::MacOnly;
    header.timestamp_ms = static_cast<std::uint64_t>(now_ms);
    header.msg_count = 12345;
    header.direction = direction;
    header.ids = ids;

    AmsFrame frame;
    frame.header = header;
    frame.payload = bytes_from_string("forged-s-error");
    frame.tag = Bytes(kTagSize, 0x5a);
    return frame.encode();
}

Bytes forged_initialization_frame(const EntityIds& ids, std::int64_t now_ms) {
    AmsHeader header;
    header.type = MsgType::Init;
    header.mode = ProtectMode::None;
    header.timestamp_ms = static_cast<std::uint64_t>(now_ms);
    header.direction = Direction::GroundToAir;
    header.ids = ids;

    Bytes payload(kRandomSize, 0x61);
    payload.push_back(0x00);
    payload.push_back(0x08);
    const Bytes forged_signature(8, 0x01);
    payload.insert(payload.end(), forged_signature.begin(), forged_signature.end());

    AmsFrame frame;
    frame.header = header;
    frame.payload = std::move(payload);
    return frame.encode();
}

AMSTEST(crypto_primitives_known_vectors) {
    CHECK(sha256(Bytes{}) ==
          from_hex("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK(sha256(bytes_from_string("abc")) ==
          from_hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    const Bytes hmac_key(20, 0x0b);
    CHECK(hmac_sha256(hmac_key, bytes_from_string("Hi There")) ==
          from_hex("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));

    const Bytes hkdf_input(22, 0x0b);
    const Bytes hkdf_salt = from_hex("000102030405060708090a0b0c");
    const Bytes hkdf_info = from_hex("f0f1f2f3f4f5f6f7f8f9");
    CHECK(hkdf_sha256(hkdf_input, hkdf_salt, hkdf_info, 42) ==
          from_hex("3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
                   "34007208d5b887185865"));

    const Bytes random_one = random_bytes(32);
    const Bytes random_two = random_bytes(32);
    CHECK(random_one.size() == 32);
    CHECK(!constant_time_equal(random_one, random_two));

    const Bytes equal_left(32, 0x10);
    const Bytes equal_right(32, 0x10);
    CHECK(constant_time_equal(equal_left, equal_right));
    const Bytes canceling_differences_left(32, 0x00);
    Bytes canceling_differences_right(32, 0x00);
    canceling_differences_right[0] = 0x01;
    canceling_differences_right[1] = 0x01;
    CHECK(!constant_time_equal(canceling_differences_left,
                               canceling_differences_right));
    CHECK(!constant_time_equal(Bytes(32, 0x01), Bytes(31, 0x01)));
}

AMSTEST(handshake_establishment_bidirectional_data) {
    TestHarness harness;
    harness.establish();

    const Bytes air_message = bytes_from_string("flight-plan: AC-TEST-01 -> GND-01");
    AmsResult<Bytes> air_wire =
        harness.air->send_data("flight-plan", air_message, ProtectMode::EncryptMac);
    REQUIRE(air_wire.ok);

    AmsIncoming ground_incoming = harness.ground->process(air_wire.value);
    REQUIRE(ground_incoming.status.ok);
    CHECK(ground_incoming.data.category == "flight-plan");
    CHECK(string_from_bytes(ground_incoming.data.plaintext) ==
          string_from_bytes(air_message));
    CHECK(ground_incoming.data.msg_count == 1);
    CHECK(ground_incoming.data.epoch == 0);

    const Bytes ground_message = bytes_from_string("maintenance telemetry: GND-01 -> AC");
    AmsResult<Bytes> ground_wire =
        harness.ground->send_data("telemetry", ground_message,
                                  ProtectMode::EncryptMac);
    REQUIRE(ground_wire.ok);

    AmsIncoming air_incoming = harness.air->process(ground_wire.value);
    REQUIRE(air_incoming.status.ok);
    CHECK(air_incoming.data.category == "telemetry");
    CHECK(string_from_bytes(air_incoming.data.plaintext) ==
          string_from_bytes(ground_message));
    CHECK(air_incoming.data.msg_count == 1);

    CHECK(harness.air->last_send_count(Direction::AirToGround) == 1);
    CHECK(harness.ground->last_send_count(Direction::GroundToAir) == 1);
}

AMSTEST(handshake_transcript_tamper_rejected) {
    TestHarness harness;

    AmsResult<Bytes> init = harness.air->start_handshake();
    REQUIRE(init.ok);
    Bytes tampered_init = init.value;
    tampered_init[11] ^= 0x01;

    AmsIncoming tampered_result = harness.ground->process(tampered_init);
    CHECK(!tampered_result.status.ok);
    CHECK(tampered_result.status.code == ErrorCode::SignatureInvalid);
    CHECK(!harness.ground->established());

    AmsResult<Bytes> fresh_init = harness.air->start_handshake();
    REQUIRE(fresh_init.ok);
    AmsIncoming response = harness.ground->process(fresh_init.value);
    REQUIRE(response.status.ok);
    REQUIRE(!response.response.empty());

    Bytes tampered_response = response.response;
    tampered_response.back() ^= 0x01;
    AmsIncoming bad_response = harness.air->process(tampered_response);
    CHECK(!bad_response.status.ok);
    CHECK(bad_response.status.code == ErrorCode::AuthenticationFailed);

    AmsIncoming valid_response = harness.air->process(response.response);
    CHECK(valid_response.status.ok);
    CHECK(harness.air->established());
    CHECK(harness.ground->established());
}

AMSTEST(reflection_attack_direction_key_separation) {
    TestHarness harness;
    harness.establish();

    const Bytes downlink_message = bytes_from_string("downlink reflected payload");
    AmsResult<Bytes> downlink_wire = harness.air->send_data(
        "flight-plan", downlink_message, ProtectMode::EncryptMac);
    REQUIRE(downlink_wire.ok);

    AmsFrame downlink_frame;
    ErrorCode decode_error = ErrorCode::Ok;
    REQUIRE(AmsFrame::decode(downlink_wire.value, downlink_frame, decode_error));
    CHECK(downlink_frame.header.direction == Direction::AirToGround);

    AmsIncoming legitimate = harness.ground->process(downlink_wire.value);
    REQUIRE(legitimate.status.ok);
    CHECK(string_from_bytes(legitimate.data.plaintext) ==
          string_from_bytes(downlink_message));

    AmsResult<AmsOpenedData> reflected_to_uplink =
        harness.air->channel(Direction::GroundToAir).open_data(downlink_frame);
    CHECK(!reflected_to_uplink.ok);
    CHECK(reflected_to_uplink.code == ErrorCode::AuthenticationFailed);

    const Bytes uplink_message = bytes_from_string("uplink reflected payload");
    AmsResult<Bytes> uplink_wire = harness.ground->send_data(
        "telemetry", uplink_message, ProtectMode::EncryptMac);
    REQUIRE(uplink_wire.ok);

    AmsFrame uplink_frame;
    REQUIRE(AmsFrame::decode(uplink_wire.value, uplink_frame, decode_error));
    CHECK(uplink_frame.header.direction == Direction::GroundToAir);

    AmsResult<AmsOpenedData> reflected_to_downlink =
        harness.ground->channel(Direction::AirToGround).open_data(uplink_frame);
    CHECK(!reflected_to_downlink.ok);
    CHECK(reflected_to_downlink.code == ErrorCode::AuthenticationFailed);
}

AMSTEST(policy_downgrade_rejected) {
    PolicyTable policy(ProtectMode::MacOnly);
    TestHarness harness(kDefaultRekeyAtCount, 12, std::move(policy));
    harness.establish();

    AmsResult<Bytes> mac_only = harness.ground->send_data(
        "maintenance-command", bytes_from_string("mac-only-command"),
        ProtectMode::MacOnly);
    REQUIRE(mac_only.ok);
    AmsIncoming mac_rejected = harness.air->process(mac_only.value);
    CHECK(!mac_rejected.status.ok);
    CHECK(mac_rejected.status.code == ErrorCode::PolicyDowngrade);

    AmsResult<Bytes> plain = harness.ground->send_data(
        "maintenance-command", bytes_from_string("plain-command"),
        ProtectMode::None);
    REQUIRE(plain.ok);
    AmsIncoming plain_rejected = harness.air->process(plain.value);
    CHECK(!plain_rejected.status.ok);
    CHECK(plain_rejected.status.code == ErrorCode::PolicyDowngrade);

    AmsResult<Bytes> encrypted = harness.ground->send_data(
        "maintenance-command", bytes_from_string("encrypted-command"),
        ProtectMode::EncryptMac);
    REQUIRE(encrypted.ok);
    AmsIncoming encrypted_accepted = harness.air->process(encrypted.value);
    REQUIRE(encrypted_accepted.status.ok);
    CHECK(string_from_bytes(encrypted_accepted.data.plaintext) ==
          "encrypted-command");

    AmsResult<Bytes> allowed_mac_category = harness.ground->send_data(
        "flight-plan", bytes_from_string("mac-allowed-category"),
        ProtectMode::MacOnly);
    REQUIRE(allowed_mac_category.ok);
    AmsIncoming allowed_accepted = harness.air->process(allowed_mac_category.value);
    CHECK(allowed_accepted.status.ok);
}

AMSTEST(counter_threshold_rekey_and_old_key_destruction) {
    TestHarness harness(4, 12);
    harness.establish();

    std::vector<Bytes> old_frames;
    for (std::uint32_t index = 1; index <= 3; ++index) {
        const std::string text = "counter-frame-" + std::to_string(index);
        AmsResult<Bytes> frame = harness.air->send_data(
            "flight-plan", bytes_from_string(text), ProtectMode::EncryptMac);
        REQUIRE(frame.ok);
        old_frames.push_back(frame.value);

        AmsIncoming incoming = harness.ground->process(frame.value);
        REQUIRE(incoming.status.ok);
        CHECK(incoming.data.msg_count == index);
        CHECK(string_from_bytes(incoming.data.plaintext) == text);
    }

    CHECK(harness.air->channel(Direction::AirToGround).last_sent_count() == 3);
    AmsResult<Bytes> exhausted = harness.air->send_data(
        "flight-plan", bytes_from_string("should-not-send"),
        ProtectMode::EncryptMac);
    CHECK(!exhausted.ok);
    CHECK(exhausted.code == ErrorCode::RekeyRequired);

    AmsResult<Bytes> rekey_request = harness.air->start_rekey(Direction::AirToGround);
    REQUIRE(rekey_request.ok);
    AmsFrame request_frame;
    ErrorCode decode_error = ErrorCode::Ok;
    REQUIRE(AmsFrame::decode(rekey_request.value, request_frame, decode_error));
    CHECK(request_frame.header.msg_count == 4);
    CHECK(request_frame.header.epoch == 0);
    CHECK((request_frame.header.flags & kRekeyRequestFlag) != 0);

    AmsIncoming rekey_response = harness.ground->process(rekey_request.value);
    REQUIRE(rekey_response.status.ok);
    REQUIRE(!rekey_response.response.empty());
    CHECK(harness.ground->epoch() == 1);

    AmsIncoming rekey_completion = harness.air->process(rekey_response.response);
    REQUIRE(rekey_completion.status.ok);
    CHECK(harness.air->epoch() == 1);

    AmsResult<Bytes> new_air_frame = harness.air->send_data(
        "flight-plan", bytes_from_string("after-rekey-air"),
        ProtectMode::EncryptMac);
    REQUIRE(new_air_frame.ok);
    AmsFrame new_air_header;
    REQUIRE(AmsFrame::decode(new_air_frame.value, new_air_header, decode_error));
    CHECK(new_air_header.header.msg_count == 1);
    CHECK(new_air_header.header.epoch == 1);

    AmsIncoming new_air_incoming = harness.ground->process(new_air_frame.value);
    REQUIRE(new_air_incoming.status.ok);
    CHECK(string_from_bytes(new_air_incoming.data.plaintext) ==
          "after-rekey-air");

    AmsResult<Bytes> new_ground_frame = harness.ground->send_data(
        "telemetry", bytes_from_string("after-rekey-ground"),
        ProtectMode::EncryptMac);
    REQUIRE(new_ground_frame.ok);
    AmsIncoming new_ground_incoming = harness.air->process(new_ground_frame.value);
    REQUIRE(new_ground_incoming.status.ok);
    CHECK(string_from_bytes(new_ground_incoming.data.plaintext) ==
          "after-rekey-ground");

    for (const Bytes& old_frame : old_frames) {
        AmsIncoming old_replay = harness.ground->process(old_frame);
        CHECK(!old_replay.status.ok);
        CHECK(old_replay.status.code == ErrorCode::AuthenticationFailed);
    }
}

AMSTEST(unauthenticated_messages_do_not_reset_session) {
    TestHarness harness;
    harness.establish();

    AmsResult<Bytes> good_before = harness.air->send_data(
        "flight-plan", bytes_from_string("state-before-attacks"),
        ProtectMode::EncryptMac);
    REQUIRE(good_before.ok);
    AmsIncoming good_before_incoming = harness.ground->process(good_before.value);
    REQUIRE(good_before_incoming.status.ok);

    const std::uint32_t air_send_before =
        harness.air->last_send_count(Direction::AirToGround);
    const std::uint32_t ground_recv_before =
        harness.ground->channel(Direction::AirToGround).recv_high_water();
    CHECK(air_send_before == 1);
    CHECK(ground_recv_before == 1);

    const Bytes forged_err_to_air =
        forged_error_frame(harness.ids, harness.now_ms, Direction::GroundToAir);
    AmsIncoming err_attack_air = harness.air->process(forged_err_to_air);
    CHECK(!err_attack_air.status.ok);
    CHECK(err_attack_air.status.code == ErrorCode::AuthenticationFailed);

    const Bytes forged_init_to_air =
        forged_initialization_frame(harness.ids, harness.now_ms);
    AmsIncoming init_attack_air = harness.air->process(forged_init_to_air);
    CHECK(!init_attack_air.status.ok);
    CHECK(init_attack_air.status.code == ErrorCode::SignatureInvalid);

    const Bytes forged_err_to_ground =
        forged_error_frame(harness.ids, harness.now_ms, Direction::AirToGround);
    AmsIncoming err_attack_ground = harness.ground->process(forged_err_to_ground);
    CHECK(!err_attack_ground.status.ok);
    CHECK(err_attack_ground.status.code == ErrorCode::AuthenticationFailed);

    CHECK(harness.air->established());
    CHECK(harness.ground->established());
    CHECK(harness.air->last_send_count(Direction::AirToGround) == air_send_before);
    CHECK(harness.ground->channel(Direction::AirToGround).recv_high_water() ==
          ground_recv_before);

    AmsResult<Bytes> good_after = harness.air->send_data(
        "flight-plan", bytes_from_string("state-after-attacks"),
        ProtectMode::EncryptMac);
    REQUIRE(good_after.ok);
    AmsIncoming good_after_incoming = harness.ground->process(good_after.value);
    REQUIRE(good_after_incoming.status.ok);
    CHECK(good_after_incoming.data.msg_count == 2);

    AmsResult<Bytes> ground_after = harness.ground->send_data(
        "telemetry", bytes_from_string("ground-still-alive"),
        ProtectMode::EncryptMac);
    REQUIRE(ground_after.ok);
    AmsIncoming ground_after_incoming = harness.air->process(ground_after.value);
    CHECK(ground_after_incoming.status.ok);
}

AMSTEST(failure_rate_limiting_and_window_recovery) {
    AmsConfig config = make_test_config(kDefaultRekeyAtCount, 3);
    config.failure_window_ms = 1000;
    std::int64_t now_ms = 1000000LL;
    EntityIds ids{"AC-TEST-01", "GND-01", "POL-A"};
    AmsEndpoint endpoint(config, Role::Aircraft, ids, PolicyTable{},
                         SignatureCallbacks{},
                         [&now_ms]() -> std::int64_t { return now_ms; });

    const Bytes garbage{0x01, 0x02, 0x03, 0x04};
    for (int index = 0; index < 3; ++index) {
        AmsIncoming result = endpoint.process(garbage);
        CHECK(!result.status.ok);
        CHECK(result.status.code != ErrorCode::RateLimited);
    }

    AmsIncoming limited = endpoint.process(garbage);
    CHECK(!limited.status.ok);
    CHECK(limited.status.code == ErrorCode::RateLimited);

    now_ms += 1001;
    AmsIncoming recovered = endpoint.process(garbage);
    CHECK(!recovered.status.ok);
    CHECK(recovered.status.code != ErrorCode::RateLimited);
}

AMSTEST(policy_identifier_binding_mismatch) {
    TestHarness harness;
    AmsConfig config = make_test_config(kDefaultRekeyAtCount, 12);
    EntityIds other_policy_ids{"AC-TEST-01", "GND-01", "POL-OTHER"};
    AmsEndpoint other_ground(config, Role::Ground, other_policy_ids,
                             PolicyTable(ProtectMode::EncryptMac),
                             make_test_signatures(),
                             [&harness]() -> std::int64_t { return harness.now_ms; });

    AmsResult<Bytes> init = harness.air->start_handshake();
    REQUIRE(init.ok);
    AmsIncoming mismatch = other_ground.process(init.value);
    CHECK(!mismatch.status.ok);
    CHECK(mismatch.status.code == ErrorCode::PolicyMismatch);
    CHECK(!other_ground.established());
}

AMSTEST(replay_window_wrap_and_duplicate) {
    ReplayWindow window(32);
    CHECK(window.accept(0x00ffffffu));
    CHECK(!window.accept(0x00000001u));
    CHECK(!window.accept(0x00ffffffu));

    ReplayWindow ordered(32);
    CHECK(ordered.accept(100));
    CHECK(ordered.accept(101));
    CHECK(!ordered.accept(101));
    CHECK(ordered.accept(99));
    CHECK(!ordered.accept(99));
    CHECK(!ordered.accept(60));
    CHECK(ordered.accept(102));
    CHECK(ordered.high_water() == 102);

    ReplayWindow strict_like(1);
    CHECK(strict_like.accept(1));
    CHECK(!strict_like.accept(1));
    CHECK(strict_like.accept(2));
    CHECK(!strict_like.accept(1));
}

} // namespace

int main() {
    std::cout << "ARINC 823 C++17 engine unit tests\n";
    for (const TestEntry& test : g_tests) {
        std::cout << "[ RUN      ] " << test.name << '\n';
        test.function();
        std::cout << "[ COMPLETE ] " << test.name << '\n';
    }

    std::cout << "Checks: " << g_checks << ", failures: " << g_failures << '\n';
    if (g_failures != 0) {
        return 1;
    }
    std::cout << "All tests passed.\n";
    return 0;
}
