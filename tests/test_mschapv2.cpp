#include "mschapv2/mschapv2.h"
#include "reference_crypto.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const char* expression, int line) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

template <typename T>
const T& require_ok(const mschapv2::Result<T>& result, int line) {
    ++checks;
    if (!result.ok()) {
        ++failures;
        std::cerr << "FAIL line " << line << ": expected success, got "
                  << mschapv2::error_name(result.error()) << " ("
                  << result.message() << ")\n";
        static const T empty{};
        return empty;
    }
    return result.value();
}

#define REQUIRE_OK(result) require_ok((result), __LINE__)

template <typename T>
void expect_error(const mschapv2::Result<T>& result,
                  mschapv2::ErrorCode expected, int line) {
    ++checks;
    if (!result.ok() && result.error() == expected) {
        return;
    }
    ++failures;
    std::cerr << "FAIL line " << line << ": expected error "
              << mschapv2::error_name(expected) << ", got "
              << mschapv2::error_name(result.error()) << " ("
              << result.message() << ")\n";
}

#define EXPECT_ERROR(result, code) \
    expect_error((result), (code), __LINE__)

template <std::size_t N>
std::array<std::uint8_t, N> hex_array(const char* hex) {
    std::array<std::uint8_t, N> output{};
    for (std::size_t i = 0; i < N; ++i) {
        auto value = [](char ch) -> std::uint8_t {
            if (ch >= '0' && ch <= '9') {
                return static_cast<std::uint8_t>(ch - '0');
            }
            if (ch >= 'A' && ch <= 'F') {
                return static_cast<std::uint8_t>(ch - 'A' + 10);
            }
            return static_cast<std::uint8_t>(ch - 'a' + 10);
        };
        output[i] = static_cast<std::uint8_t>(
            (value(hex[i * 2]) << 4U) | value(hex[i * 2 + 1]));
    }
    return output;
}

template <std::size_t N>
std::string hex_string(const std::array<std::uint8_t, N>& bytes) {
    std::ostringstream out;
    out << std::uppercase << std::hex << std::setfill('0');
    for (std::uint8_t byte : bytes) {
        out << std::setw(2) << static_cast<unsigned>(byte);
    }
    return out.str();
}

void append_be16(mschapv2::Bytes& packet, std::uint16_t value) {
    packet.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    packet.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

mschapv2::Bytes make_challenge(
    std::uint8_t identifier,
    const mschapv2::ByteArray16& challenge,
    const std::string& name = "User",
    std::uint16_t declared_length = 0, std::uint16_t value_size = 16,
    std::uint8_t code = 1) {
    mschapv2::Bytes packet;
    packet.push_back(code);
    packet.push_back(identifier);
    const std::uint16_t actual_length = static_cast<std::uint16_t>(
        6 + challenge.size() + name.size());
    append_be16(packet, declared_length == 0 ? actual_length
                                             : declared_length);
    append_be16(packet, value_size);
    packet.insert(packet.end(), challenge.begin(), challenge.end());
    packet.insert(packet.end(), name.begin(), name.end());
    return packet;
}

mschapv2::Bytes make_response(
    std::uint8_t identifier,
    const mschapv2::ByteArray16& peer_challenge,
    const mschapv2::ByteArray24& nt_response,
    const std::string& name = "User",
    const std::array<std::uint8_t, 8>& reserved = {},
    std::uint8_t flags = 0, std::uint16_t value_size = 49,
    std::uint8_t code = 2) {
    mschapv2::Bytes packet;
    packet.push_back(code);
    packet.push_back(identifier);
    const std::uint16_t actual_length = static_cast<std::uint16_t>(
        6 + 49 + name.size());
    append_be16(packet, actual_length);
    append_be16(packet, value_size);
    packet.insert(packet.end(), peer_challenge.begin(),
                  peer_challenge.end());
    packet.insert(packet.end(), reserved.begin(), reserved.end());
    packet.insert(packet.end(), nt_response.begin(), nt_response.end());
    packet.push_back(flags);
    packet.insert(packet.end(), name.begin(), name.end());
    return packet;
}

mschapv2::Bytes make_success(std::uint8_t identifier,
                             const std::string& s_value,
                             const std::string& message = {}) {
    std::string payload = "S=" + s_value;
    if (!message.empty()) {
        payload += " M=" + message;
    }

    mschapv2::Bytes packet;
    packet.push_back(3);
    packet.push_back(identifier);
    append_be16(
        packet, static_cast<std::uint16_t>(4 + payload.size()));
    packet.insert(packet.end(), payload.begin(), payload.end());
    return packet;
}

mschapv2::Bytes make_failure(std::uint8_t identifier,
                             const std::string& payload) {
    mschapv2::Bytes packet;
    packet.push_back(4);
    packet.push_back(identifier);
    append_be16(
        packet, static_cast<std::uint16_t>(4 + payload.size()));
    packet.insert(packet.end(), payload.begin(), payload.end());
    return packet;
}

const mschapv2::CryptoBackend kCrypto = testcrypto::make_backend();

void test_reference_primitives() {
    const auto empty_md4 = testcrypto::md4(nullptr, 0);
    CHECK(hex_string(empty_md4) == "31D6CFE0D16AE931B73C59D7E0C089C0");

    const char* abc = "abc";
    const auto abc_md4 =
        testcrypto::md4(reinterpret_cast<const std::uint8_t*>(abc), 3);
    CHECK(hex_string(abc_md4) == "A448017AAF21D8525FC10AE87AA6729D");

    const auto abc_sha1 =
        testcrypto::sha1(reinterpret_cast<const std::uint8_t*>(abc), 3);
    CHECK(hex_string(abc_sha1) ==
          "A9993E364706816ABA3E25717850C26C9CD0D89D");

    const auto des_key = hex_array<8>("133457799BBCDFF1");
    const auto des_plain = hex_array<8>("0123456789ABCDEF");
    const auto des_cipher = testcrypto::des_encrypt(des_key, des_plain);
    CHECK(hex_string(des_cipher) == "85E813540F0AB405");
}

struct RfcVector {
    std::string password = "clientPass";
    std::string user_name = "User";
    mschapv2::ByteArray16 auth_challenge =
        hex_array<16>("5B5D7C7D7B3F2F3E3C2C602132262628");
    mschapv2::ByteArray16 peer_challenge =
        hex_array<16>("21402324255E262A28295F2B3A337C7E");
    mschapv2::ByteArray16 password_hash =
        hex_array<16>("44EBBA8D5312B8D611474411F56989AE");
    mschapv2::ByteArray16 password_hash_hash =
        hex_array<16>("41C00C584BD2D91C4017A2A12FA59F3F");
    mschapv2::ByteArray8 challenge =
        hex_array<8>("D02E4386BCE91226");
    mschapv2::ByteArray24 nt_response =
        hex_array<24>("82309ECD8D708B5EA08FAA3981CD83544233114A3D85D6DF");
    mschapv2::ByteArray16 master_key =
        hex_array<16>("FDECE3717A8C838CB388E527AE3CDD31");
};

void test_rfc2759_and_3079_vectors() {
    const RfcVector vector;

    const auto password_hash =
        REQUIRE_OK(mschapv2::nt_password_hash(vector.password, kCrypto));
    CHECK(hex_string(password_hash) == hex_string(vector.password_hash));

    const auto password_hash_hash = testcrypto::md4(
        password_hash.data(), password_hash.size());
    CHECK(hex_string(password_hash_hash) ==
          hex_string(vector.password_hash_hash));

    const auto challenge = REQUIRE_OK(mschapv2::challenge_hash(
        vector.peer_challenge, vector.auth_challenge,
        mschapv2::ByteView::from(vector.user_name), kCrypto));
    CHECK(hex_string(challenge) == hex_string(vector.challenge));

    const auto generated = REQUIRE_OK(mschapv2::generate_nt_response(
        vector.auth_challenge, vector.peer_challenge,
        mschapv2::ByteView::from(vector.user_name), vector.password, kCrypto));
    CHECK(hex_string(generated.challenge) == hex_string(vector.challenge));
    CHECK(hex_string(generated.nt_response) ==
          hex_string(vector.nt_response));

    const auto master_key = REQUIRE_OK(mschapv2::get_master_key(
        vector.password_hash_hash, vector.nt_response, kCrypto));
    CHECK(hex_string(master_key) == hex_string(vector.master_key));

    const auto authenticator = REQUIRE_OK(
        mschapv2::generate_authenticator_response(
            vector.password_hash_hash, vector.nt_response, vector.challenge,
            kCrypto));
    CHECK(authenticator.text.size() == 42);
    CHECK(authenticator.text.rfind("S=", 0) == 0);
    CHECK(hex_string(authenticator.digest) ==
          "407A5589115FD0D6209F510FE9C04566932CDA56");

    const auto session_keys =
        REQUIRE_OK(mschapv2::derive_session_keys(master_key, kCrypto));
    CHECK(hex_string(session_keys.client_to_server) ==
          "D5F0E9521E3EA9589645E86051C82226");
    CHECK(hex_string(session_keys.server_to_client) ==
          "8B7CDC149B993A1BA118CB153F56DCCB");
}

void test_packet_decoding() {
    const RfcVector vector;

    const auto challenge_packet =
        make_challenge(0xA7, vector.auth_challenge);
    const auto parsed_challenge =
        REQUIRE_OK(mschapv2::parse_challenge(
            mschapv2::ByteView::from(challenge_packet)));
    CHECK(parsed_challenge.identifier == 0xA7);
    CHECK(parsed_challenge.length == challenge_packet.size());
    CHECK(parsed_challenge.value_size == 16);
    CHECK(parsed_challenge.name == "User");
    CHECK(hex_string(parsed_challenge.authenticator_challenge) ==
          hex_string(vector.auth_challenge));

    const auto response_packet = make_response(
        0xA7, vector.peer_challenge, vector.nt_response, "DOMAIN\\User");
    const auto parsed_response =
        REQUIRE_OK(mschapv2::parse_response(
            mschapv2::ByteView::from(response_packet)));
    CHECK(parsed_response.identifier == 0xA7);
    CHECK(parsed_response.value_size == 49);
    CHECK(parsed_response.flags == 0);
    CHECK(parsed_response.name == "DOMAIN\\User");
    CHECK(hex_string(parsed_response.nt_response) ==
          hex_string(vector.nt_response));

    const auto response_without_name = make_response(
        0xA7, vector.peer_challenge, vector.nt_response, "");
    const auto parsed_without_name =
        REQUIRE_OK(mschapv2::parse_response(
            mschapv2::ByteView::from(response_without_name)));
    CHECK(parsed_without_name.name.empty());

    const auto success_packet = make_success(
        0xA7, "D66A17A1AAE68D8C0A7A0E68F6A3A3C8A1B2C3D4",
        "Authentication succeeded");
    const auto parsed_success = mschapv2::parse_success(
        mschapv2::ByteView::from(success_packet));
    CHECK(parsed_success.ok());
    if (parsed_success.ok()) {
        CHECK(parsed_success->identifier == 0xA7);
        CHECK(parsed_success->fields.s.has_value());
        CHECK(parsed_success->authenticator_response_text ==
              "S=D66A17A1AAE68D8C0A7A0E68F6A3A3C8A1B2C3D4");
        CHECK(parsed_success->fields.m.value() ==
              "Authentication succeeded");
    }

    const auto failure_packet = make_failure(
        0xA7, "E=691 R=0 C=0011223344556677 V=3 M=Bad password");
    const auto parsed_failure =
        REQUIRE_OK(mschapv2::parse_failure(
            mschapv2::ByteView::from(failure_packet)));
    CHECK(parsed_failure.fields.e.value() == "691");
    CHECK(parsed_failure.fields.r.value() == "0");
    CHECK(parsed_failure.fields.c.value() == "0011223344556677");
    CHECK(parsed_failure.fields.v.value() == "3");
    CHECK(parsed_failure.fields.m.value() == "Bad password");

    const std::string terminated_name = std::string("User") + '\0';
    const auto terminated_packet =
        make_challenge(0xA7, vector.auth_challenge, terminated_name);
    const auto terminated_challenge =
        REQUIRE_OK(mschapv2::parse_challenge(
            mschapv2::ByteView::from(terminated_packet)));
    CHECK(terminated_challenge.name == "User");

    const std::string long_name(300, 'x');
    const auto long_challenge_packet =
        make_challenge(0xFE, vector.auth_challenge, long_name);
    const auto long_challenge =
        REQUIRE_OK(mschapv2::parse_challenge(long_challenge_packet));
    CHECK(long_challenge.identifier == 0xFE);
    CHECK(long_challenge.length == long_challenge_packet.size());
    CHECK(long_challenge.name == long_name);

    const auto lowercase_success = make_success(
        0xA7, "407a5589115fd0d6209f510fe9c04566932cda56");
    const auto parsed_lowercase =
        REQUIRE_OK(mschapv2::parse_success(
            mschapv2::ByteView::from(lowercase_success)));
    CHECK(parsed_lowercase.fields.s.value() ==
          "407A5589115FD0D6209F510FE9C04566932CDA56");

    auto success_version = make_success(
        0xA7, "407A5589115FD0D6209F510FE9C04566932CDA56");
    success_version.insert(success_version.end(), {' ', 'V', '=', '3'});
    success_version[2] = static_cast<std::uint8_t>(
        static_cast<std::uint16_t>(success_version.size()) >> 8U);
    success_version[3] = static_cast<std::uint8_t>(
        static_cast<std::uint16_t>(success_version.size()) & 0xFFU);
    const auto parsed_success_version =
        REQUIRE_OK(mschapv2::parse_success(
            mschapv2::ByteView::from(success_version)));
    CHECK(parsed_success_version.fields.v.value() == "3");
}

void test_decoding_rejections() {
    const RfcVector vector;

    auto wrong_code = make_challenge(1, vector.auth_challenge);
    wrong_code[0] = 2;
    EXPECT_ERROR(mschapv2::parse_challenge(
                     mschapv2::ByteView::from(wrong_code)),
                 mschapv2::ErrorCode::UnexpectedCode);

    auto wrong_length = make_challenge(1, vector.auth_challenge);
    wrong_length[3] = static_cast<std::uint8_t>(wrong_length[3] + 1);
    EXPECT_ERROR(mschapv2::parse_challenge(
                     mschapv2::ByteView::from(wrong_length)),
                 mschapv2::ErrorCode::LengthMismatch);

    auto empty_name = make_challenge(1, vector.auth_challenge, "");
    EXPECT_ERROR(mschapv2::parse_challenge(
                     mschapv2::ByteView::from(empty_name)),
                 mschapv2::ErrorCode::EmptyName);

    auto v1_challenge =
        make_challenge(1, vector.auth_challenge, "User", 0, 8);
    EXPECT_ERROR(mschapv2::parse_challenge(
                     mschapv2::ByteView::from(v1_challenge)),
                 mschapv2::ErrorCode::LegacyFallback);

    auto bad_challenge_size =
        make_challenge(1, vector.auth_challenge, "User", 0, 15);
    EXPECT_ERROR(mschapv2::parse_challenge(
                     mschapv2::ByteView::from(bad_challenge_size)),
                 mschapv2::ErrorCode::InvalidValueSize);

    const auto response = make_response(
        1, vector.peer_challenge, vector.nt_response);

    auto bad_reserved = response;
    bad_reserved[22 + 3] = 0x80;
    EXPECT_ERROR(mschapv2::parse_response(
                     mschapv2::ByteView::from(bad_reserved)),
                 mschapv2::ErrorCode::ReservedBitsNonZero);

    auto bad_flags = response;
    bad_flags[54] = 0x01;
    EXPECT_ERROR(mschapv2::parse_response(
                     mschapv2::ByteView::from(bad_flags)),
                 mschapv2::ErrorCode::InvalidFlags);

    auto response_length = response;
    response_length[2] = static_cast<std::uint8_t>(
        static_cast<std::uint16_t>(response_length.size() + 1) & 0xFFU);
    EXPECT_ERROR(mschapv2::parse_response(
                     mschapv2::ByteView::from(response_length)),
                 mschapv2::ErrorCode::LengthMismatch);

    mschapv2::ByteArray24 zero_response{};
    auto lm_only = make_response(1, vector.peer_challenge, zero_response);
    EXPECT_ERROR(mschapv2::parse_response(
                     mschapv2::ByteView::from(lm_only)),
                 mschapv2::ErrorCode::LegacyFallback);

    auto v1_value_size = make_response(
        1, vector.peer_challenge, vector.nt_response, "User", {}, 0, 24);
    EXPECT_ERROR(mschapv2::parse_response(
                     mschapv2::ByteView::from(v1_value_size)),
                 mschapv2::ErrorCode::LegacyFallback);

    auto version_two = make_success(
        1, "D66A17A1AAE68D8C0A7A0E68F6A3A3C8A1B2C3D4");
    version_two.insert(version_two.end(), {' ', 'V', '=', '2'});
    version_two[3] = static_cast<std::uint8_t>(
        static_cast<std::uint16_t>(version_two.size()) & 0xFFU);
    version_two[2] = 0;
    EXPECT_ERROR(mschapv2::parse_success(
                     mschapv2::ByteView::from(version_two)),
                 mschapv2::ErrorCode::UnsupportedVersion);

    auto failure_v2 =
        make_failure(1, "E=691 R=0 V=2 M=Version downgrade");
    EXPECT_ERROR(mschapv2::parse_failure(
                     mschapv2::ByteView::from(failure_v2)),
                 mschapv2::ErrorCode::UnsupportedVersion);

    auto failure_no_version = make_failure(1, "E=691 M=No version");
    EXPECT_ERROR(mschapv2::parse_failure(
                     mschapv2::ByteView::from(failure_no_version)),
                 mschapv2::ErrorCode::MissingRequiredField);

    auto duplicate_field =
        make_failure(1, "E=691 E=691 V=3 M=Duplicate");
    EXPECT_ERROR(mschapv2::parse_failure(
                     mschapv2::ByteView::from(duplicate_field)),
                 mschapv2::ErrorCode::DuplicateField);

    auto unknown_field = make_failure(1, "E=691 V=3 X=Unknown");
    EXPECT_ERROR(mschapv2::parse_failure(
                     mschapv2::ByteView::from(unknown_field)),
                 mschapv2::ErrorCode::UnknownField);

    auto short_s = make_success(1, "D66A");
    EXPECT_ERROR(mschapv2::parse_success(
                     mschapv2::ByteView::from(short_s)),
                 mschapv2::ErrorCode::InvalidAuthenticatorResponse);

    auto missing_s = make_failure(1, "E=691 V=3 M=Failure");
    missing_s[0] = 3;
    EXPECT_ERROR(mschapv2::parse_success(
                     mschapv2::ByteView::from(missing_s)),
                 mschapv2::ErrorCode::MissingRequiredField);
}

void test_valid_mutual_and_keys() {
    const RfcVector vector;
    const auto nt = REQUIRE_OK(mschapv2::generate_nt_response(
        vector.auth_challenge, vector.peer_challenge,
        mschapv2::ByteView::from(vector.user_name), vector.password, kCrypto));
    const auto expected_auth = REQUIRE_OK(
        mschapv2::generate_authenticator_response(
            vector.password_hash_hash, vector.nt_response, vector.challenge,
            kCrypto));

    const auto challenge_packet =
        make_challenge(0x33, vector.auth_challenge);
    const auto response_packet =
        make_response(0x33, vector.peer_challenge, nt.nt_response);
    const auto success_packet = make_success(
        0x33, expected_auth.text.substr(2), "Welcome");

    mschapv2::ReplayGuard replay;
    auto session = mschapv2::verify_handshake(
        mschapv2::ByteView::from(challenge_packet),
        mschapv2::ByteView::from(response_packet),
        mschapv2::ByteView::from(success_packet), vector.password, kCrypto,
        replay);
    CHECK(session.ok());
    if (session.ok()) {
        CHECK(session->identifier == 0x33);
        CHECK(session->user_name == "User");
        CHECK(hex_string(session->nt_response) ==
              hex_string(vector.nt_response));
        CHECK(hex_string(session->master_key) ==
              hex_string(vector.master_key));
        CHECK(hex_string(session->session_keys.client_to_server).size() ==
              32);
        CHECK(hex_string(session->authenticator_response) ==
              hex_string(expected_auth.digest));
        const auto expected_master = REQUIRE_OK(
            mschapv2::get_master_key(vector.password_hash_hash,
                                     vector.nt_response, kCrypto));
        CHECK(hex_string(session->master_key) == hex_string(expected_master));
        CHECK(hex_string(session->session_keys.client_to_server) ==
              "D5F0E9521E3EA9589645E86051C82226");
        CHECK(hex_string(session->session_keys.server_to_client) ==
              "8B7CDC149B993A1BA118CB153F56DCCB");
    }

    mschapv2::ReplayGuard replay2;
    CHECK(replay2.check_and_record(vector.auth_challenge,
                                   vector.peer_challenge) ==
          mschapv2::ErrorCode::None);
    CHECK(replay2.check_and_record(vector.auth_challenge,
                                   vector.peer_challenge) ==
          mschapv2::ErrorCode::ReplayDetected);
    CHECK(replay2.check_and_record(vector.auth_challenge,
                                   vector.auth_challenge) ==
          mschapv2::ErrorCode::ReflectionDetected);
    CHECK(replay2.size() == 2);

    const auto next_auth =
        hex_array<16>("000102030405060708090A0B0C0D0E0F");
    CHECK(replay2.check_and_record(next_auth, vector.peer_challenge) ==
          mschapv2::ErrorCode::ReplayDetected);
}

void test_replay_and_reflection() {
    const RfcVector vector;
    const auto challenge_packet =
        make_challenge(0x10, vector.auth_challenge);
    const auto nt = REQUIRE_OK(mschapv2::generate_nt_response(
        vector.auth_challenge, vector.peer_challenge,
        mschapv2::ByteView::from(vector.user_name), vector.password, kCrypto));
    const auto response_packet =
        make_response(0x10, vector.peer_challenge, nt.nt_response);
    const auto expected_auth = REQUIRE_OK(
        mschapv2::generate_authenticator_response(
            vector.password_hash_hash, vector.nt_response, vector.challenge,
            kCrypto));
    const auto success_packet = make_success(0x10,
                                             expected_auth.text.substr(2));

    mschapv2::ReplayGuard replay;
    CHECK(mschapv2::verify_handshake(
              mschapv2::ByteView::from(challenge_packet),
              mschapv2::ByteView::from(response_packet),
              mschapv2::ByteView::from(success_packet), vector.password,
              kCrypto, replay)
              .ok());

    const auto replay_result = mschapv2::verify_handshake(
        mschapv2::ByteView::from(challenge_packet),
        mschapv2::ByteView::from(response_packet),
        mschapv2::ByteView::from(success_packet), vector.password, kCrypto,
        replay);
    EXPECT_ERROR(replay_result, mschapv2::ErrorCode::ReplayDetected);

    auto reflected_response = make_response(
        0x11, vector.auth_challenge, vector.nt_response);
    const auto reflected_nt = REQUIRE_OK(mschapv2::generate_nt_response(
        vector.auth_challenge, vector.auth_challenge,
        mschapv2::ByteView::from(vector.user_name), vector.password, kCrypto));
    reflected_response = make_response(0x11, vector.auth_challenge,
                                       reflected_nt.nt_response);
    const auto reflected_challenge =
        make_challenge(0x11, vector.auth_challenge);
    mschapv2::ReplayGuard reflection_guard;
    mschapv2::HandshakeVerifier verifier(kCrypto, reflection_guard);
    CHECK(verifier.accept_challenge(
              mschapv2::ByteView::from(reflected_challenge))
              .ok());
    const auto reflected = verifier.accept_response(
        mschapv2::ByteView::from(reflected_response), vector.password);
    EXPECT_ERROR(reflected, mschapv2::ErrorCode::ReflectionDetected);
    CHECK(reflection_guard.size() == 0);
}

void test_forged_authenticator_response_and_state() {
    const RfcVector vector;
    const auto nt = REQUIRE_OK(mschapv2::generate_nt_response(
        vector.auth_challenge, vector.peer_challenge,
        mschapv2::ByteView::from(vector.user_name), vector.password, kCrypto));
    const auto challenge_packet =
        make_challenge(0x44, vector.auth_challenge);
    const auto response_packet =
        make_response(0x44, vector.peer_challenge, nt.nt_response);
    const auto forged_success =
        make_success(0x44, "0000000000000000000000000000000000000000");

    mschapv2::HandshakeVerifier verifier(kCrypto);
    auto skipped = verifier.accept_success(
        mschapv2::ByteView::from(forged_success));
    EXPECT_ERROR(skipped, mschapv2::ErrorCode::InvalidState);

    CHECK(verifier.accept_challenge(
              mschapv2::ByteView::from(challenge_packet))
              .ok());
    CHECK(verifier.accept_response(
              mschapv2::ByteView::from(response_packet), vector.password)
              .ok());
    auto forged = verifier.accept_success(
        mschapv2::ByteView::from(forged_success));
    EXPECT_ERROR(forged, mschapv2::ErrorCode::AuthenticatorResponseMismatch);
    CHECK(verifier.state() == mschapv2::HandshakeState::Failed);
    CHECK(verifier.accept_success(
              mschapv2::ByteView::from(forged_success))
              .ok() == false);
}

void test_identifier_and_wrong_password() {
    const RfcVector vector;
    const auto challenge_packet =
        make_challenge(0x70, vector.auth_challenge);
    const auto response_packet =
        make_response(0x71, vector.peer_challenge, vector.nt_response);

    mschapv2::HandshakeVerifier verifier(kCrypto);
    CHECK(verifier.accept_challenge(
              mschapv2::ByteView::from(challenge_packet))
              .ok());
    EXPECT_ERROR(verifier.accept_response(
                     mschapv2::ByteView::from(response_packet),
                     vector.password),
                 mschapv2::ErrorCode::IdentifierMismatch);

    mschapv2::HandshakeVerifier wrong_password_verifier(kCrypto);
    CHECK(wrong_password_verifier.accept_challenge(
              mschapv2::ByteView::from(challenge_packet))
              .ok());
    const auto wrong = wrong_password_verifier.accept_response(
        mschapv2::ByteView::from(make_response(
            0x70, vector.peer_challenge, vector.nt_response)),
        "wrong-password");
    EXPECT_ERROR(wrong, mschapv2::ErrorCode::AuthenticationFailed);
    CHECK(wrong_password_verifier.replay_guard().size() == 0);
}

void test_reflection_case_is_not_recorded() {
    mschapv2::ReplayGuard guard(8);
    const auto challenge =
        hex_array<16>("000102030405060708090A0B0C0D0E0F");
    const auto peer = hex_array<16>("101112131415161718191A1B1C1D1E1F");
    CHECK(guard.check_and_record(challenge, peer) ==
          mschapv2::ErrorCode::None);
    CHECK(guard.size() == 2);
    CHECK(guard.check_and_record(challenge, peer) ==
          mschapv2::ErrorCode::ReplayDetected);
    guard.reset();
    CHECK(guard.size() == 0);

    mschapv2::ReplayGuard tiny(2);
    CHECK(tiny.check_and_record(challenge, peer) ==
          mschapv2::ErrorCode::None);
    CHECK(tiny.check_and_record(
              hex_array<16>("202122232425262728292A2B2C2D2E2F"),
              hex_array<16>("303132333435363738393A3B3C3D3E3F")) ==
          mschapv2::ErrorCode::ReplayCapacityExceeded);

    mschapv2::ReplayGuard reflection_only(8);
    const auto same =
        hex_array<16>("404142434445464748494A4B4C4D4E4F");
    CHECK(reflection_only.check_and_record(same, same) ==
          mschapv2::ErrorCode::ReflectionDetected);
    CHECK(reflection_only.size() == 0);
}

void test_replay_guard_concurrency() {
    mschapv2::ReplayGuard guard(8);
    const auto challenge =
        hex_array<16>("505152535455565758595A5B5C5D5E5F");
    const auto peer =
        hex_array<16>("606162636465666768696A6B6C6D6E6F");
    std::atomic<int> accepted{0};
    std::vector<std::thread> workers;
    for (int i = 0; i < 8; ++i) {
        workers.emplace_back([&] {
            if (guard.check_and_record(challenge, peer) ==
                mschapv2::ErrorCode::None) {
                ++accepted;
            }
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }
    CHECK(accepted == 1);
    CHECK(guard.size() == 2);
}

void test_password_encoding_and_limits() {
    const auto bytes =
        REQUIRE_OK(mschapv2::utf8_to_utf16le("p\xC3\xA4ss"));
    const mschapv2::Bytes expected = {
        'p', 0, 0xE4, 0, 's', 0, 's', 0,
    };
    CHECK(bytes == expected);

    const auto emoji = REQUIRE_OK(mschapv2::utf8_to_utf16le("\xF0\x9F\x98\x80"));
    const mschapv2::Bytes emoji_expected = {0x3D, 0xD8, 0x00, 0xDE};
    CHECK(emoji == emoji_expected);

    EXPECT_ERROR(mschapv2::utf8_to_utf16le("\xC0\x80"),
                 mschapv2::ErrorCode::InvalidPassword);
    EXPECT_ERROR(mschapv2::utf8_to_utf16le("\xF4\x90\x80\x80"),
                 mschapv2::ErrorCode::InvalidPassword);
    EXPECT_ERROR(mschapv2::utf8_to_utf16le(std::string(257, 'a')),
                 mschapv2::ErrorCode::PasswordTooLong);

    mschapv2::CryptoBackend empty_backend;
    EXPECT_ERROR(mschapv2::nt_password_hash("secret", empty_backend),
                 mschapv2::ErrorCode::CryptoBackendMissing);

    const mschapv2::Bytes utf16 = {'s', 0, 'e', 0, 'c', 0};
    const auto direct_hash = REQUIRE_OK(mschapv2::nt_password_hash_utf16le(
        mschapv2::ByteView::from(utf16), kCrypto));
    const auto utf8_hash =
        REQUIRE_OK(mschapv2::nt_password_hash("sec", kCrypto));
    CHECK(hex_string(direct_hash) == hex_string(utf8_hash));

    const mschapv2::Bytes odd_utf16 = {'x', 0, 'y'};
    EXPECT_ERROR(mschapv2::nt_password_hash_utf16le(
                     mschapv2::ByteView::from(odd_utf16), kCrypto),
                 mschapv2::ErrorCode::InvalidPassword);
}

void test_accept_response_hash_path() {
    const RfcVector vector;
    const auto challenge_packet =
        make_challenge(0x55, vector.auth_challenge);
    const auto response_packet =
        make_response(0x55, vector.peer_challenge, vector.nt_response, "");

    mschapv2::HandshakeVerifier verifier(kCrypto);
    CHECK(verifier.accept_challenge(
              mschapv2::ByteView::from(challenge_packet))
              .ok());
    const auto verified = verifier.accept_response_hash(
        mschapv2::ByteView::from(response_packet), vector.password_hash);
    CHECK(verified.ok());
    if (verified.ok()) {
        CHECK(hex_string(verified->master_key) ==
              hex_string(vector.master_key));
        CHECK(hex_string(verified->expected_authenticator_response) ==
              "407A5589115FD0D6209F510FE9C04566932CDA56");
        CHECK(verified->expected_authenticator_response_text ==
              "S=407A5589115FD0D6209F510FE9C04566932CDA56");
    }
}

void test_missing_crypto_and_failure_transition() {
    const RfcVector vector;
    const auto challenge_packet =
        make_challenge(0x66, vector.auth_challenge);
    const auto response_packet =
        make_response(0x66, vector.peer_challenge, vector.nt_response);

    mschapv2::CryptoBackend missing_des = kCrypto;
    missing_des.des_encrypt = {};
    mschapv2::HandshakeVerifier verifier(missing_des);
    CHECK(verifier.accept_challenge(
              mschapv2::ByteView::from(challenge_packet))
              .ok());
    EXPECT_ERROR(verifier.accept_response(
                     mschapv2::ByteView::from(response_packet),
                     vector.password),
                 mschapv2::ErrorCode::CryptoBackendMissing);

    mschapv2::HandshakeVerifier failure_verifier(kCrypto);
    CHECK(failure_verifier.accept_challenge(
              mschapv2::ByteView::from(challenge_packet))
              .ok());
    const auto failure = make_failure(
        0x66, "E=691 R=0 C=0011223344556677 V=3 M=Denied");
    CHECK(failure_verifier.accept_failure(
              mschapv2::ByteView::from(failure))
              .ok());
    CHECK(failure_verifier.state() == mschapv2::HandshakeState::Failed);
}

}  // namespace

int main() {
    test_reference_primitives();
    test_rfc2759_and_3079_vectors();
    test_packet_decoding();
    test_decoding_rejections();
    test_valid_mutual_and_keys();
    test_replay_and_reflection();
    test_forged_authenticator_response_and_state();
    test_identifier_and_wrong_password();
    test_reflection_case_is_not_recorded();
    test_password_encoding_and_limits();
    test_accept_response_hash_path();
    test_missing_crypto_and_failure_transition();
    test_replay_guard_concurrency();

    std::cout << checks << " checks, " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
