#include "eapfast/eapfast.hpp"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int checks = 0;
int failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << file << ':' << line << ": CHECK failed: " << expression
                  << '\n';
    }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)

using eapfast::Bytes;

std::uint8_t hex_digit(char value) {
    if (value >= '0' && value <= '9') {
        return static_cast<std::uint8_t>(value - '0');
    }
    if (value >= 'a' && value <= 'f') {
        return static_cast<std::uint8_t>(value - 'a' + 10);
    }
    if (value >= 'A' && value <= 'F') {
        return static_cast<std::uint8_t>(value - 'A' + 10);
    }
    throw std::runtime_error("invalid hex digit");
}

Bytes hex(const std::string& text) {
    if (text.size() % 2 != 0) {
        throw std::runtime_error("hex string must have even length");
    }
    Bytes output(text.size() / 2);
    for (std::size_t i = 0; i < output.size(); ++i) {
        output[i] = static_cast<std::uint8_t>(
            (hex_digit(text[i * 2]) << 4U) | hex_digit(text[i * 2 + 1]));
    }
    return output;
}

Bytes repeated(std::uint8_t value, std::size_t size) {
    return Bytes(size, value);
}

void expect_error(eapfast::ErrorCode code, const std::function<void()>& action,
                  const char* expression, const char* file, int line) {
    ++checks;
    try {
        action();
        ++failures;
        std::cerr << file << ':' << line << ": expected " << expression
                  << " to throw\n";
    } catch (const eapfast::Error& error) {
        if (error.code() != code) {
            ++failures;
            std::cerr << file << ':' << line << ": wrong error code for "
                      << expression << ": " << static_cast<int>(error.code())
                      << '\n';
        }
    } catch (const std::exception& error) {
        ++failures;
        std::cerr << file << ':' << line << ": non-eapfast exception for "
                  << expression << ": " << error.what() << '\n';
    }
}

#define EXPECT_ERROR(code, expression) \
    expect_error((code), [&]() { expression; }, #expression, __FILE__, __LINE__)

void test_hash_and_hmac() {
    CHECK(eapfast::crypto::sha256(eapfast::ByteSpan("abc")) ==
          hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    const Bytes key = repeated(0x0b, 20);
    CHECK(eapfast::crypto::hmac_sha256(key, eapfast::ByteSpan("Hi There")) ==
          hex("b0344c61d8db38535ca8afceaf0bf12b"
              "881dc200c9833da726e9376c2e32cff7"));
}

void test_aes_gcm_vectors() {
    const Bytes key = repeated(0, 16);
    const Bytes nonce = repeated(0, 12);
    const Bytes plaintext = repeated(0, 16);

    const auto encrypted =
        eapfast::crypto::aes_128_gcm_encrypt(key, nonce, plaintext, {});
    CHECK(encrypted.ciphertext ==
          hex("0388dace60b6a392f328c2b971b2fe78"));
    CHECK(encrypted.tag == hex("ab6e47d42cec13bdf53a67b21257bddf"));

    Bytes decrypted;
    CHECK(eapfast::crypto::aes_128_gcm_decrypt(
        key, nonce, encrypted.ciphertext, encrypted.tag, {}, decrypted));
    CHECK(decrypted == plaintext);

    const auto empty = eapfast::crypto::aes_128_gcm_encrypt(key, nonce, {}, {});
    CHECK(empty.ciphertext.empty());
    CHECK(empty.tag == hex("58e2fccefa7e3061367f1d57a4e7455a"));

    Bytes tampered_tag = encrypted.tag;
    tampered_tag[0] ^= 0x01;
    CHECK(!eapfast::crypto::aes_128_gcm_decrypt(
        key, nonce, encrypted.ciphertext, tampered_tag, {}, decrypted));
    CHECK(decrypted.empty());

    const Bytes nist_key =
        hex("feffe9928665731c6d6a8f9467308308");
    const Bytes nist_nonce = hex("cafebabefacedbaddecaf888");
    const Bytes nist_plaintext =
        hex("d9313225f88406e5a55909c5aff5269a"
            "86a7a9531534f7da2e4c303d8a318a72"
            "1c3c0c95956809532fcf0e2449a6b525"
            "b16aedf5aa0de657ba637b39");
    const Bytes nist_aad = hex("feedfacedeadbeeffeedfacedeadbeefabaddad2");
    const auto nist_encrypted = eapfast::crypto::aes_128_gcm_encrypt(
        nist_key, nist_nonce, nist_plaintext, nist_aad);
    CHECK(nist_encrypted.ciphertext ==
          hex("42831ec2217774244b7221b784d0d49c"
              "e3aa212f2c02a4e035c17e2329aca12e"
              "21d514b25466931c7d8f6a5aac84aa05"
              "1ba30b396a0aac973d58e091"));
    CHECK(nist_encrypted.tag == hex("5bc94fbc3221a5db94fae95ae7121a47"));

    Bytes nist_decrypted;
    CHECK(eapfast::crypto::aes_128_gcm_decrypt(
        nist_key, nist_nonce, nist_encrypted.ciphertext,
        nist_encrypted.tag, nist_aad, nist_decrypted));
    CHECK(nist_decrypted == nist_plaintext);
}

void test_t_prf() {
    const Bytes key = repeated(0x11, 40);
    const Bytes seed = repeated(0x22, 32);
    const Bytes first = eapfast::crypto::t_prf_sha256(
        key, eapfast::ByteSpan("T-PRF test"), seed, 60);
    const Bytes second = eapfast::crypto::t_prf_sha256(
        key, eapfast::ByteSpan("T-PRF test"), seed, 64);
    CHECK(first.size() == 60);
    CHECK(second.size() == 64);
    CHECK(Bytes(first.begin(), first.begin() + 60) !=
          Bytes(second.begin(), second.begin() + 60));
}

void test_tlv_parsing() {
    const Bytes pac_tlv = eapfast::tlv::encode(12, repeated(0xaa, 3), true);
    const auto values = eapfast::tlv::parse(
        pac_tlv, {static_cast<std::uint16_t>(eapfast::tlv::Type::crypto_binding)});
    CHECK(values.size() == 1);
    CHECK(values[0].type == 12);
    CHECK(values[0].mandatory);
    CHECK(values[0].value == repeated(0xaa, 3));

    const Bytes optional_unknown = eapfast::tlv::encode(0x2222, {}, false);
    const auto optional = eapfast::tlv::parse(optional_unknown, {});
    CHECK(optional.size() == 1);
    CHECK(optional[0].type == 0x2222);
    CHECK(!optional[0].mandatory);

    EXPECT_ERROR(eapfast::ErrorCode::unknown_mandatory_tlv,
                 eapfast::tlv::parse(eapfast::tlv::encode(0x2222, {}, true), {}));

    Bytes reserved = eapfast::tlv::encode(12, {}, false);
    reserved[0] = static_cast<std::uint8_t>(reserved[0] | 0x40U);
    EXPECT_ERROR(eapfast::ErrorCode::reserved_bit_set,
                 eapfast::tlv::parse(reserved, {12}));

    Bytes truncated = eapfast::tlv::encode(12, repeated(0xaa, 3), true);
    truncated.pop_back();
    EXPECT_ERROR(eapfast::ErrorCode::malformed_tlv,
                 eapfast::tlv::parse(truncated, {12}));
}

eapfast::PacCredential make_credential() {
    eapfast::PacCredential credential;
    credential.pac_key = repeated(0x42, 32);
    credential.authority_id = repeated(0x31, 16);
    credential.identity = hex("49442d313233343536");
    credential.expires_at_unix = 2000000000U;
    credential.authority_id_info = hex("4149442d494e464f");
    return credential;
}

void test_pac_sealing() {
    const Bytes master_key = repeated(0x7f, 32);
    eapfast::PacServer server(master_key);
    const eapfast::PacCredential credential = make_credential();
    const Bytes nonce = hex("0102030405060708090a0b0c");

    const Bytes opaque = server.seal(credential, nonce);
    const eapfast::PacCredential recovered =
        server.unseal(opaque, credential.authority_id, 1900000000U);

    CHECK(recovered.pac_key == credential.pac_key);
    CHECK(recovered.authority_id == credential.authority_id);
    CHECK(recovered.identity == credential.identity);
    CHECK(recovered.expires_at_unix == credential.expires_at_unix);
    CHECK(recovered.authority_id_info == credential.authority_id_info);

    Bytes wrong_authority = credential.authority_id;
    wrong_authority[0] ^= 0x01;
    EXPECT_ERROR(eapfast::ErrorCode::authority_id_mismatch,
                 server.unseal(opaque, wrong_authority, 1900000000U));

    EXPECT_ERROR(eapfast::ErrorCode::pac_expired,
                 server.unseal(opaque, credential.authority_id,
                               credential.expires_at_unix));

    Bytes tampered = opaque;
    tampered[20] ^= 0x01;
    EXPECT_ERROR(eapfast::ErrorCode::pac_authentication_failed,
                 server.unseal(tampered, credential.authority_id, 1900000000U));

    eapfast::PacServer wrong_master(repeated(0x11, 32));
    EXPECT_ERROR(eapfast::ErrorCode::pac_authentication_failed,
                 wrong_master.unseal(opaque, credential.authority_id,
                                     1900000000U));

    Bytes malformed = opaque;
    malformed.pop_back();
    EXPECT_ERROR(eapfast::ErrorCode::invalid_pac_opaque,
                 server.unseal(malformed, credential.authority_id,
                               1900000000U));
}

Bytes make_session_key_seed(std::uint8_t base) {
    Bytes seed(40);
    for (std::size_t i = 0; i < seed.size(); ++i) {
        seed[i] = static_cast<std::uint8_t>(base + i);
    }
    return seed;
}

void test_crypto_binding() {
    const Bytes session_id = hex("2b000102030405060708090a0b0c0d0e");
    const Bytes sks = make_session_key_seed(0x10);
    const Bytes inner_msk = repeated(0x55, 32);

    const eapfast::CompoundKeys keys =
        eapfast::derive_compound_keys(sks, {inner_msk});
    CHECK(keys.simck.size() == 40);
    CHECK(keys.cmk.size() == 20);
    CHECK(keys.simck == hex(
        "dc85c0cd5e642fa8eb951e8e0b6a8dd755d92122"
        "e209d01b2ba103ab6197ecbd8d847a1a70f085cc"));
    CHECK(keys.cmk == hex("f1466fc1aba051af56d7fba8f6557ce64246559a"));

    eapfast::CryptoBindingServer server(session_id, sks);
    const Bytes request = server.begin({inner_msk});
    CHECK(request.size() == 60);
    CHECK(request[0] == 0x80 && request[1] == 12);
    CHECK(request[2] == 0 && request[3] == 56);
    CHECK(request[4] == 1);
    CHECK(request[5] == 0);
    CHECK(request[6] == 1);
    CHECK(request[7] == 0);
    CHECK((request[39] & 1U) == 0);

    const Bytes response =
        eapfast::make_crypto_binding_response(request, keys.cmk);
    CHECK(response.size() == 60);
    CHECK(response[7] == 1);
    CHECK(response[39] == static_cast<std::uint8_t>(request[39] | 1U));
    CHECK(std::equal(request.begin() + 8, request.begin() + 39, response.begin() + 8));

    server.verify_response(response);
    CHECK(server.is_verified());
    CHECK(server.keys().simck == keys.simck);
    CHECK(server.keys().cmk == keys.cmk);

    EXPECT_ERROR(eapfast::ErrorCode::crypto_binding_replay,
                 server.verify_response(response));

    Bytes without_mandatory = response;
    without_mandatory[0] =
        static_cast<std::uint8_t>(without_mandatory[0] & 0x7fU);
    eapfast::CryptoBindingServer mandatory_server(session_id, sks);
    mandatory_server.begin({inner_msk});
    EXPECT_ERROR(eapfast::ErrorCode::invalid_crypto_binding,
                 mandatory_server.verify_response(without_mandatory));

    Bytes bad_nonce = response;
    bad_nonce[39] ^= 0x02;
    eapfast::CryptoBindingServer nonce_server(session_id, sks);
    nonce_server.begin({inner_msk});
    EXPECT_ERROR(eapfast::ErrorCode::invalid_crypto_binding,
                 nonce_server.verify_response(bad_nonce));

    eapfast::CryptoBindingServer tamper_server(session_id, sks);
    const Bytes tamper_request = tamper_server.begin({inner_msk});
    const Bytes tamper_response =
        eapfast::make_crypto_binding_response(tamper_request, keys.cmk);
    Bytes bad_response = tamper_response;
    bad_response[45] ^= 0x01;
    EXPECT_ERROR(eapfast::ErrorCode::invalid_crypto_binding,
                 tamper_server.verify_response(bad_response));

    eapfast::CryptoBindingServer missing_server(session_id, sks);
    missing_server.begin({inner_msk});
    EXPECT_ERROR(eapfast::ErrorCode::crypto_binding_missing,
                 missing_server.verify_response(eapfast::tlv::encode(1, {})));

    eapfast::CryptoBindingServer replay_server(session_id, sks);
    const Bytes replay_request = replay_server.begin({inner_msk});
    const Bytes replay_response =
        eapfast::make_crypto_binding_response(replay_request, keys.cmk);
    replay_server.verify_response(replay_response);
    EXPECT_ERROR(eapfast::ErrorCode::crypto_binding_replay,
                 replay_server.verify_response(replay_response));

    eapfast::CryptoBindingServer unknown_server(session_id, sks);
    const Bytes unknown_request = unknown_server.begin({inner_msk});
    const Bytes unknown_response =
        eapfast::make_crypto_binding_response(unknown_request, keys.cmk);
    EXPECT_ERROR(
        eapfast::ErrorCode::unknown_mandatory_tlv,
        unknown_server.verify_response(eapfast::concat(
            {eapfast::ByteSpan(unknown_response),
             eapfast::ByteSpan(eapfast::tlv::encode(0x2222, {}, true))})));

    eapfast::CryptoBindingServer optional_server(session_id, sks);
    const Bytes optional_request = optional_server.begin({inner_msk});
    const Bytes optional_response =
        eapfast::make_crypto_binding_response(optional_request, keys.cmk);
    optional_server.verify_response(eapfast::concat(
        {eapfast::ByteSpan(optional_response),
         eapfast::ByteSpan(eapfast::tlv::encode(0x2222, {}, false))}));
    CHECK(optional_server.is_verified());
}

struct SessionFixture {
    Bytes master_key = repeated(0x7a, 32);
    eapfast::PacCredential credential = make_credential();
    eapfast::PacServer pac_server{master_key};
    Bytes opaque;

    SessionFixture() {
        opaque = pac_server.seal(
            credential, eapfast::ByteSpan(hex("0102030405060708090a0b0c")));
    }
};

void test_session_state_machine() {
    SessionFixture fixture;
    eapfast::EapFastServerSession session(
        fixture.pac_server, fixture.credential.authority_id, 1900000000U);

    const Bytes sks = make_session_key_seed(0x20);
    const Bytes client_random = repeated(0x61, 32);
    const Bytes server_random = repeated(0x62, 32);
    session.establish_tunnel(fixture.opaque, sks, client_random, server_random);
    CHECK(session.state() == eapfast::SessionState::tunnel_established);
    CHECK(session.session_id().size() == 65);

    const Bytes inner_msk = repeated(0x77, 32);
    const Bytes request = session.inner_authentication_success({inner_msk});
    CHECK(session.state() == eapfast::SessionState::awaiting_crypto_binding);
    CHECK(!session.is_authenticated());
    EXPECT_ERROR(eapfast::ErrorCode::crypto_binding_missing,
                 session.compound_keys());

    const eapfast::CompoundKeys keys =
        eapfast::derive_compound_keys(sks, {inner_msk});
    const Bytes response =
        eapfast::make_crypto_binding_response(request, keys.cmk);
    session.complete_with_crypto_binding(response);
    CHECK(session.is_authenticated());
    CHECK(session.state() == eapfast::SessionState::authenticated);
    CHECK(session.compound_keys().simck == keys.simck);

    EXPECT_ERROR(eapfast::ErrorCode::crypto_binding_replay,
                 session.complete_with_crypto_binding(response));

    eapfast::EapFastServerSession skip_session(
        fixture.pac_server, fixture.credential.authority_id, 1900000000U);
    skip_session.establish_tunnel(fixture.opaque, sks, client_random,
                                  server_random);
    skip_session.inner_authentication_success({inner_msk});
    EXPECT_ERROR(eapfast::ErrorCode::crypto_binding_missing,
                 skip_session.complete_with_crypto_binding(
                     eapfast::tlv::encode(1, {})));
    CHECK(!skip_session.is_authenticated());
    CHECK(skip_session.state() == eapfast::SessionState::failed);
}

void test_tunnel_splicing() {
    SessionFixture fixture;
    const Bytes sks_left = make_session_key_seed(0x30);
    const Bytes sks_right = make_session_key_seed(0x80);
    const Bytes left_random = repeated(0x11, 32);
    const Bytes right_random = repeated(0x22, 32);
    const Bytes inner_msk = repeated(0x99, 32);

    eapfast::EapFastServerSession left(
        fixture.pac_server, fixture.credential.authority_id, 1900000000U);
    left.establish_tunnel(fixture.opaque, sks_left, left_random, repeated(0x33, 32));
    const Bytes left_request = left.inner_authentication_success({inner_msk});
    const Bytes left_response = eapfast::make_crypto_binding_response(
        left_request, eapfast::derive_compound_keys(sks_left, {inner_msk}).cmk);

    eapfast::EapFastServerSession right(
        fixture.pac_server, fixture.credential.authority_id, 1900000000U);
    right.establish_tunnel(fixture.opaque, sks_right, right_random,
                           repeated(0x44, 32));
    const Bytes right_request = right.inner_authentication_success({inner_msk});
    const Bytes right_response = eapfast::make_crypto_binding_response(
        right_request,
        eapfast::derive_compound_keys(sks_right, {inner_msk}).cmk);

    CHECK(left_response != right_response);
    EXPECT_ERROR(eapfast::ErrorCode::invalid_crypto_binding,
                 left.complete_with_crypto_binding(right_response));
    CHECK(!left.is_authenticated());
    CHECK(left.state() == eapfast::SessionState::failed);

    eapfast::EapFastServerSession right_ok(
        fixture.pac_server, fixture.credential.authority_id, 1900000000U);
    right_ok.establish_tunnel(fixture.opaque, sks_right, right_random,
                              repeated(0x44, 32));
    const Bytes right_request_ok =
        right_ok.inner_authentication_success({inner_msk});
    const Bytes right_response_ok = eapfast::make_crypto_binding_response(
        right_request_ok,
        eapfast::derive_compound_keys(sks_right, {inner_msk}).cmk);
    right_ok.complete_with_crypto_binding(right_response_ok);
    CHECK(right_ok.is_authenticated());
}

}  // namespace

int main() {
    try {
        test_hash_and_hmac();
        test_aes_gcm_vectors();
        test_t_prf();
        test_tlv_parsing();
        test_pac_sealing();
        test_crypto_binding();
        test_session_state_machine();
        test_tunnel_splicing();
    } catch (const std::exception& error) {
        std::cerr << "unexpected exception: " << error.what() << '\n';
        return 2;
    }

    std::cout << checks - failures << '/' << checks << " checks passed\n";
    return failures == 0 ? 0 : 1;
}
