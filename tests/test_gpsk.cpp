#include "gpsk/crypto.h"
#include "gpsk/gpsk.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

int failures = 0;

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            std::cerr << __FILE__ << ":" << __LINE__                         \
                      << " CHECK failed: " #condition "\n";                  \
            ++failures;                                                      \
        }                                                                    \
    } while (false)

std::uint8_t nibble(char c) {
    if (c >= '0' && c <= '9') {
        return static_cast<std::uint8_t>(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return static_cast<std::uint8_t>(c - 'a' + 10);
    }
    if (c >= 'A' && c <= 'F') {
        return static_cast<std::uint8_t>(c - 'A' + 10);
    }
    return 0;
}

gpsk::Bytes hex(const std::string& text) {
    gpsk::Bytes out;
    int high = -1;
    for (char c : text) {
        if (c == ' ' || c == '\n' || c == '\t' || c == '-') {
            continue;
        }
        const std::uint8_t value = nibble(c);
        if (high < 0) {
            high = value;
        } else {
            out.push_back(static_cast<std::uint8_t>((high << 4) | value));
            high = -1;
        }
    }
    return out;
}

std::string to_hex(const gpsk::Bytes& bytes) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (std::uint8_t b : bytes) {
        out.push_back(digits[b >> 4]);
        out.push_back(digits[b & 0x0f]);
    }
    return out;
}

gpsk::Bytes random_bytes(std::uint8_t start, std::size_t len) {
    gpsk::Bytes out(len);
    for (std::size_t i = 0; i < len; ++i) {
        out[i] = static_cast<std::uint8_t>(start + i * 7);
    }
    return out;
}

gpsk::RandomFn deterministic_rng(std::uint8_t seed) {
    auto state = std::make_shared<std::uint8_t>(seed);
    return [state](std::uint8_t* out, std::size_t len) {
        for (std::size_t i = 0; i < len; ++i) {
            *state = static_cast<std::uint8_t>(*state + 17U);
            out[i] = *state;
        }
        return true;
    };
}

gpsk::RandomFn fixed_rng(std::uint8_t value) {
    return [value](std::uint8_t* out, std::size_t len) {
        std::memset(out, value, len);
        return true;
    };
}

bool is_zero(const std::array<std::uint8_t, 16>& value) {
    return std::all_of(value.begin(), value.end(),
                       [](std::uint8_t v) { return v == 0; });
}

bool keys_are_zero(const gpsk::SessionKeys& keys) {
    return is_zero(keys.mk) && is_zero(keys.sk) && is_zero(keys.pk) &&
           std::all_of(keys.msk.begin(), keys.msk.end(),
                       [](std::uint8_t v) { return v == 0; }) &&
           std::all_of(keys.emsk.begin(), keys.emsk.end(),
                       [](std::uint8_t v) { return v == 0; });
}

bool arrays_equal(const std::array<std::uint8_t, 16>& a,
                  const std::array<std::uint8_t, 16>& b) {
    return std::equal(a.begin(), a.end(), b.begin());
}

bool arrays_equal64(const std::array<std::uint8_t, 64>& a,
                    const std::array<std::uint8_t, 64>& b) {
    return std::equal(a.begin(), a.end(), b.begin());
}

void test_aes_vectors() {
    const auto key = hex("000102030405060708090a0b0c0d0e0f");
    const auto plaintext = hex("00112233445566778899aabbccddeeff");
    const auto expected = hex("69c4e0d86a7b0430d8cdb78070b4c55a");
    std::array<std::uint8_t, 16> cipher{};
    std::array<std::uint8_t, 16> recovered{};

    const gpsk::Aes128 aes(key.data());
    aes.encrypt_block(plaintext.data(), cipher.data());
    CHECK(gpsk::Bytes(cipher.begin(), cipher.end()) == expected);
    aes.decrypt_block(cipher.data(), recovered.data());
    CHECK(gpsk::Bytes(recovered.begin(), recovered.end()) == plaintext);
}

void test_cmac_vectors() {
    const auto key = hex("2b7e151628aed2a6abf7158809cf4f3c");

    struct Vector {
        const char* message;
        const char* mac;
    };
    const Vector vectors[] = {
        {"", "bb1d6929e95937287fa37d129b756746"},
        {"6bc1bee22e409f96e93d7e117393172a",
         "070a16b46b4d4144f79bdd9dd04a287c"},
        {"6bc1bee22e409f96e93d7e117393172a"
         "ae2d8a571e03ac9c9eb76fac45af8e51"
         "30c81c46a35ce411",
         "dfa66747de9ae63030ca32611497c827"},
        {"6bc1bee22e409f96e93d7e117393172a"
         "ae2d8a571e03ac9c9eb76fac45af8e51"
         "30c81c46a35ce411e5fbc1191a0a52ef"
         "f69f2445df4f9b17ad2b417be66c3710",
         "51f0bebf7e3b9d92fc49741779363cfe"},
    };

    for (const auto& vector : vectors) {
        const auto message = hex(vector.message);
        std::array<std::uint8_t, 16> mac{};
        gpsk::aes_cmac_128(key.data(), message.data(), message.size(), mac.data());
        const bool ok = gpsk::Bytes(mac.begin(), mac.end()) == hex(vector.mac);
        if (!ok) {
            std::cerr << "CMAC actual="
                      << to_hex(gpsk::Bytes(mac.begin(), mac.end()))
                      << " expected=" << to_hex(hex(vector.mac)) << "\n";
        }
        CHECK(ok);
    }
}

void test_gkdf_structure() {
    const auto key = hex("000102030405060708090a0b0c0d0e0f");
    const auto seed = hex("a1a2a3a4");
    const auto out = gpsk::gkdf_128(key.data(), seed.data(), seed.size(), 48);
    CHECK(out.size() == 48);

    const auto block1 = hex("0001a1a2a3a4");
    const auto block2 = hex("0002a1a2a3a4");
    const auto block3 = hex("0003a1a2a3a4");
    std::array<std::uint8_t, 16> mac1{};
    std::array<std::uint8_t, 16> mac2{};
    std::array<std::uint8_t, 16> mac3{};
    gpsk::aes_cmac_128(key.data(), block1.data(), block1.size(), mac1.data());
    gpsk::aes_cmac_128(key.data(), block2.data(), block2.size(), mac2.data());
    gpsk::aes_cmac_128(key.data(), block3.data(), block3.size(), mac3.data());

    CHECK(gpsk::Bytes(out.begin(), out.begin() + 16) ==
          gpsk::Bytes(mac1.begin(), mac1.end()));
    CHECK(gpsk::Bytes(out.begin() + 16, out.begin() + 32) ==
          gpsk::Bytes(mac2.begin(), mac2.end()));
    CHECK(gpsk::Bytes(out.begin() + 32, out.end()) ==
          gpsk::Bytes(mac3.begin(), mac3.end()));
}

void test_wire_layouts() {
    gpsk::Gpsk1 g1;
    g1.id_server = gpsk::Bytes{'s', 'r', 'v'};
    for (std::size_t i = 0; i < g1.rand_server.size(); ++i) {
        g1.rand_server[i] = static_cast<std::uint8_t>(i);
    }
    g1.csuite_list = {gpsk::kAesCmac128};

    const auto encoded1 = gpsk::encode_gpsk1(g1);
    CHECK(encoded1.ok);
    CHECK(encoded1.value.size() == 46);
    CHECK(encoded1.value[0] == 0x01);
    CHECK(encoded1.value[1] == 0x00 && encoded1.value[2] == 0x03);
    CHECK(encoded1.value[38] == 0x00 && encoded1.value[39] == 0x06);
    CHECK(gpsk::Bytes(encoded1.value.begin() + 40,
                      encoded1.value.begin() + 46) ==
          hex("000000000001"));

    const auto decoded1 = gpsk::decode_gpsk1(encoded1.value);
    CHECK(decoded1.ok);
    CHECK(decoded1.value.id_server == g1.id_server);
    CHECK(decoded1.value.csuite_list == g1.csuite_list);

    gpsk::Gpsk2 g2;
    g2.id_client = gpsk::Bytes{'c', 'l', 'i'};
    g2.id_server = gpsk::Bytes{'s', 'r', 'v'};
    g2.rand_client.fill(0x22);
    g2.rand_server.fill(0x11);
    g2.csuite_list = {gpsk::kAesCmac128};
    g2.csuite_sel = gpsk::kAesCmac128;
    g2.pd_payload_1 = gpsk::Bytes{0xde, 0xad};
    g2.mac_server.assign(16, 0x44);
    const auto encoded2 = gpsk::encode_gpsk2(g2);
    CHECK(encoded2.ok);
    CHECK(encoded2.value[0] == 0x02);
    CHECK(encoded2.value.size() == 109);
    const auto decoded2 = gpsk::decode_gpsk2(encoded2.value);
    CHECK(decoded2.ok);
    CHECK(decoded2.value.pd_payload_1 == g2.pd_payload_1);
    CHECK(decoded2.value.mac_server == g2.mac_server);
    CHECK(decoded2.value.mac_input.size() == 2 + 3 + 2 + 3 + 64 + 2 + 6 + 6 + 2 + 2);

    gpsk::Gpsk3 g3;
    g3.id_server = gpsk::Bytes{'s', 'r', 'v'};
    g3.rand_client.fill(0x22);
    g3.rand_server.fill(0x11);
    g3.csuite_sel = gpsk::kAesCmac128;
    g3.mac_client.assign(16, 0x55);
    const auto encoded3 = gpsk::encode_gpsk3(g3);
    CHECK(encoded3.ok);
    CHECK(encoded3.value.size() == 94);
    const auto decoded3 = gpsk::decode_gpsk3(encoded3.value);
    CHECK(decoded3.ok);

    gpsk::Gpsk4 g4;
    g4.mac_client.assign(16, 0x66);
    const auto encoded4 = gpsk::encode_gpsk4(g4);
    CHECK(encoded4.ok);
    CHECK(encoded4.value.size() == 19);
    CHECK(encoded4.value[1] == 0x00 && encoded4.value[2] == 0x00);
    const auto decoded4 = gpsk::decode_gpsk4(encoded4.value);
    CHECK(decoded4.ok);
    CHECK(decoded4.value.mac_input.size() == 2);
}

struct Handshake {
    gpsk::ServerSession server;
    gpsk::ClientSession client;
    gpsk::SessionConfig server_config;
    gpsk::SessionConfig client_config;
};

Handshake make_handshake() {
    const auto psk = random_bytes(1, 32);
    gpsk::SessionConfig server_config;
    server_config.psk = psk;
    server_config.identity = gpsk::Bytes{'s', 'e', 'r', 'v', 'e', 'r'};
    server_config.allowed_suites = {gpsk::kAesCmac128};
    server_config.random = deterministic_rng(0x10);
    server_config.expected_peer_identity = gpsk::Bytes{'c', 'l', 'i', 'e', 'n', 't'};

    gpsk::SessionConfig client_config;
    client_config.psk = psk;
    client_config.identity = gpsk::Bytes{'c', 'l', 'i', 'e', 'n', 't'};
    client_config.allowed_suites = {gpsk::kAesCmac128};
    client_config.random = deterministic_rng(0x80);
    client_config.expected_peer_identity =
        gpsk::Bytes{'s', 'e', 'r', 'v', 'e', 'r'};

    return Handshake{gpsk::ServerSession(server_config),
                     gpsk::ClientSession(client_config),
                     std::move(server_config),
                     std::move(client_config)};
}

void test_full_handshake() {
    Handshake h = make_handshake();
    const auto g1 = h.server.start();
    CHECK(g1.ok);
    const auto g2 = h.client.handle_gpsk1(g1.value, gpsk::Bytes{'p', '1'});
    CHECK(g2.ok);
    const auto g3 = h.server.handle_gpsk2(g2.value, gpsk::Bytes{'p', '2'});
    CHECK(g3.ok);
    const auto g4 = h.client.handle_gpsk3(g3.value, gpsk::Bytes{'p', '3'});
    CHECK(g4.ok);
    const auto done = h.server.handle_gpsk4(g4.value);
    CHECK(done.ok);

    CHECK(h.server.completed());
    CHECK(h.client.completed());
    CHECK(arrays_equal(h.server.keys().mk, h.client.keys().mk));
    CHECK(arrays_equal(h.server.keys().sk, h.client.keys().sk));
    CHECK(arrays_equal(h.server.keys().pk, h.client.keys().pk));
    CHECK(arrays_equal64(h.server.keys().msk, h.client.keys().msk));
    CHECK(arrays_equal64(h.server.keys().emsk, h.client.keys().emsk));
    CHECK((h.server.received_payload_1() == gpsk::Bytes{'p', '1'}));
    CHECK((h.client.received_payload_2() == gpsk::Bytes{'p', '2'}));
    CHECK((h.server.received_payload_3() == gpsk::Bytes{'p', '3'}));
    CHECK(!keys_are_zero(h.server.keys()));
}

void test_ciphersuite_list_downgrade_blocked() {
    const auto psk = random_bytes(9, 32);
    gpsk::SessionConfig server_config;
    server_config.psk = psk;
    server_config.identity = gpsk::Bytes{'s', 'e', 'r', 'v', 'e', 'r'};
    server_config.offered_suites = {gpsk::kHmacSha256, gpsk::kAesCmac128};
    server_config.allowed_suites = {gpsk::kAesCmac128};
    server_config.random = deterministic_rng(0x20);

    gpsk::SessionConfig client_config;
    client_config.psk = psk;
    client_config.identity = gpsk::Bytes{'c', 'l', 'i', 'e', 'n', 't'};
    client_config.allowed_suites = {gpsk::kAesCmac128};
    client_config.random = deterministic_rng(0x90);

    gpsk::ServerSession server(server_config);
    gpsk::ClientSession client(client_config);
    const auto g1 = server.start();
    CHECK(g1.ok);
    const auto g2 = client.handle_gpsk1(g1.value);
    CHECK(g2.ok);
    const auto parsed = gpsk::decode_gpsk2(g2.value);
    CHECK(parsed.ok);
    CHECK(parsed.value.csuite_list.size() == 2);

    auto tampered = parsed.value;
    tampered.csuite_list = {gpsk::kAesCmac128};
    const auto encoded = gpsk::encode_gpsk2(tampered);
    CHECK(encoded.ok);
    CHECK(!server.handle_gpsk2(encoded.value).ok);
    CHECK(server.last_error() == gpsk::Error::CiphersuiteListMismatch);
    CHECK(server.state() == gpsk::SessionState::Failed);
    CHECK(keys_are_zero(server.keys()));
}

void test_selected_suite_policy_blocked() {
    const auto psk = random_bytes(3, 32);
    gpsk::SessionConfig server_config;
    server_config.psk = psk;
    server_config.identity = gpsk::Bytes{'s', 'e', 'r', 'v', 'e', 'r'};
    server_config.offered_suites = {gpsk::kAesCmac128, gpsk::kHmacSha256};
    server_config.allowed_suites = {gpsk::kAesCmac128};
    server_config.random = deterministic_rng(0x30);

    gpsk::SessionConfig client_config;
    client_config.psk = psk;
    client_config.identity = gpsk::Bytes{'c', 'l', 'i', 'e', 'n', 't'};
    client_config.allowed_suites = {gpsk::kAesCmac128};
    client_config.random = deterministic_rng(0xa0);

    gpsk::ServerSession server(server_config);
    gpsk::ClientSession client(client_config);
    const auto g1 = server.start();
    CHECK(g1.ok);
    const auto g2 = client.handle_gpsk1(g1.value);
    CHECK(g2.ok);
    const auto parsed = gpsk::decode_gpsk2(g2.value);
    CHECK(parsed.ok);

    auto tampered = parsed.value;
    tampered.csuite_sel = gpsk::kHmacSha256;
    tampered.mac_server.assign(32, 0);
    const auto encoded = gpsk::encode_gpsk2(tampered);
    CHECK(encoded.ok);
    CHECK(!server.handle_gpsk2(encoded.value).ok);
    CHECK(server.last_error() == gpsk::Error::CiphersuiteNotAllowed);
    CHECK(keys_are_zero(server.keys()));
}

void test_mac_tamper_gpsk2() {
    Handshake h = make_handshake();
    const auto g1 = h.server.start();
    CHECK(g1.ok);
    const auto g2 = h.client.handle_gpsk1(g1.value);
    CHECK(g2.ok);
    const auto parsed = gpsk::decode_gpsk2(g2.value);
    CHECK(parsed.ok);
    auto tampered = parsed.value;
    tampered.mac_server[0] ^= 0x80U;
    const auto encoded = gpsk::encode_gpsk2(tampered);
    CHECK(encoded.ok);
    CHECK(!h.server.handle_gpsk2(encoded.value).ok);
    CHECK(h.server.last_error() == gpsk::Error::MacVerificationFailed);
    CHECK(h.server.state() == gpsk::SessionState::Failed);
    CHECK(keys_are_zero(h.server.keys()));
}

void test_payload_is_covered_by_mac() {
    Handshake h = make_handshake();
    const auto g1 = h.server.start();
    CHECK(g1.ok);
    const auto g2 = h.client.handle_gpsk1(g1.value, gpsk::Bytes{1, 2, 3});
    CHECK(g2.ok);
    const auto parsed = gpsk::decode_gpsk2(g2.value);
    CHECK(parsed.ok);
    auto tampered = parsed.value;
    tampered.pd_payload_1 = gpsk::Bytes{1, 2, 4};
    const auto encoded = gpsk::encode_gpsk2(tampered);
    CHECK(encoded.ok);
    CHECK(!h.server.handle_gpsk2(encoded.value).ok);
    CHECK(h.server.last_error() == gpsk::Error::MacVerificationFailed);
    CHECK(keys_are_zero(h.server.keys()));
}

void test_mac_tamper_gpsk3() {
    Handshake h = make_handshake();
    const auto g1 = h.server.start();
    CHECK(g1.ok);
    const auto g2 = h.client.handle_gpsk1(g1.value);
    CHECK(g2.ok);
    const auto g3 = h.server.handle_gpsk2(g2.value);
    CHECK(g3.ok);
    const auto parsed = gpsk::decode_gpsk3(g3.value);
    CHECK(parsed.ok);
    auto tampered = parsed.value;
    tampered.mac_client[7] ^= 0x01U;
    const auto encoded = gpsk::encode_gpsk3(tampered);
    CHECK(encoded.ok);
    CHECK(!h.client.handle_gpsk3(encoded.value).ok);
    CHECK(h.client.last_error() == gpsk::Error::MacVerificationFailed);
    CHECK(h.client.state() == gpsk::SessionState::Failed);
    CHECK(keys_are_zero(h.client.keys()));
}

void test_mac_tamper_gpsk4() {
    Handshake h = make_handshake();
    const auto g1 = h.server.start();
    CHECK(g1.ok);
    const auto g2 = h.client.handle_gpsk1(g1.value);
    CHECK(g2.ok);
    const auto g3 = h.server.handle_gpsk2(g2.value);
    CHECK(g3.ok);
    const auto g4 = h.client.handle_gpsk3(g3.value);
    CHECK(g4.ok);
    const auto parsed = gpsk::decode_gpsk4(g4.value);
    CHECK(parsed.ok);
    auto tampered = parsed.value;
    tampered.mac_client[15] ^= 0x04U;
    const auto encoded = gpsk::encode_gpsk4(tampered);
    CHECK(encoded.ok);
    CHECK(!h.server.handle_gpsk4(encoded.value).ok);
    CHECK(h.server.last_error() == gpsk::Error::MacVerificationFailed);
    CHECK(keys_are_zero(h.server.keys()));
}

void test_random_reflection_blocked() {
    Handshake h = make_handshake();
    const auto g1 = h.server.start();
    CHECK(g1.ok);
    const auto g2 = h.client.handle_gpsk1(g1.value);
    CHECK(g2.ok);
    const auto parsed = gpsk::decode_gpsk2(g2.value);
    CHECK(parsed.ok);
    auto tampered = parsed.value;
    tampered.rand_client = tampered.rand_server;
    const auto encoded = gpsk::encode_gpsk2(tampered);
    CHECK(encoded.ok);
    CHECK(!h.server.handle_gpsk2(encoded.value).ok);
    CHECK(h.server.last_error() == gpsk::Error::RandomReflection);
    CHECK(keys_are_zero(h.server.keys()));
}

void test_client_random_reflection_blocked() {
    const auto psk = random_bytes(5, 32);
    gpsk::SessionConfig server_config;
    server_config.psk = psk;
    server_config.identity = gpsk::Bytes{'s'};
    server_config.random = fixed_rng(0x42);

    gpsk::SessionConfig client_config;
    client_config.psk = psk;
    client_config.identity = gpsk::Bytes{'c'};
    client_config.random = fixed_rng(0x42);

    gpsk::ServerSession server(server_config);
    gpsk::ClientSession client(client_config);
    const auto g1 = server.start();
    CHECK(g1.ok);
    CHECK(!client.handle_gpsk1(g1.value).ok);
    CHECK(client.last_error() == gpsk::Error::RandomReflection);
    CHECK(keys_are_zero(client.keys()));
}

void test_empty_identity_and_lengths() {
    gpsk::Gpsk1 empty;
    empty.csuite_list = {gpsk::kAesCmac128};
    const auto encoded = gpsk::encode_gpsk1(empty);
    CHECK(!encoded.ok);
    CHECK(encoded.error == gpsk::Error::EmptyIdentity);

    gpsk::Bytes raw;
    raw.push_back(0x01);
    raw.push_back(0x00);
    raw.push_back(0x00);
    raw.insert(raw.end(), 32, 0x5a);
    raw.push_back(0x00);
    raw.push_back(0x06);
    const auto suite = gpsk::encode_ciphersuite(gpsk::kAesCmac128);
    raw.insert(raw.end(), suite.begin(), suite.end());
    const auto decoded = gpsk::decode_gpsk1(raw);
    CHECK(!decoded.ok);
    CHECK(decoded.error == gpsk::Error::EmptyIdentity);

    gpsk::SessionConfig config;
    config.psk = random_bytes(1, 16);
    config.identity = {};
    gpsk::ServerSession server(config);
    const auto started = server.start();
    CHECK(!started.ok);
    CHECK(started.error == gpsk::Error::InvalidConfiguration);
}

void test_oversized_payload_and_bounds() {
    gpsk::Gpsk2 message;
    message.id_client = gpsk::Bytes{'c'};
    message.id_server = gpsk::Bytes{'s'};
    message.csuite_list = {gpsk::kAesCmac128};
    message.csuite_sel = gpsk::kAesCmac128;
    message.mac_server.assign(16, 0);
    message.pd_payload_1.assign(65536, 0x41);
    const auto encoded = gpsk::encode_gpsk2(message);
    CHECK(!encoded.ok);
    CHECK(encoded.error == gpsk::Error::LengthOverflow);

    gpsk::Bytes raw;
    raw.push_back(0x02);
    raw.push_back(0x00);
    raw.push_back(0x01);
    raw.push_back('c');
    raw.push_back(0x00);
    raw.push_back(0x01);
    raw.push_back('s');
    raw.insert(raw.end(), 64, 0x33);
    raw.push_back(0x00);
    raw.push_back(0x06);
    raw.push_back(0x00);
    raw.push_back(0x00);
    raw.push_back(0x00);
    raw.push_back(0x00);
    raw.push_back(0x00);
    raw.push_back(0x01);
    raw.push_back(0x00);
    raw.push_back(0x00);
    raw.push_back(0x00);
    raw.push_back(0x00);
    raw.push_back(0x00);
    raw.push_back(0x01);
    raw.push_back(0xff);
    raw.push_back(0xff);
    raw.insert(raw.end(), 16, 0);
    const auto bounded = gpsk::decode_gpsk2(raw);
    CHECK(!bounded.ok);
    if (bounded.error != gpsk::Error::LengthOverflow) {
        std::cerr << "bounded decode error: "
                  << static_cast<int>(bounded.error) << "\n";
    }
    CHECK(bounded.error == gpsk::Error::LengthOverflow);

    gpsk::Bytes g4raw{0x04, 0x00, 0x00};
    g4raw.insert(g4raw.end(), 16, 0x00);
    g4raw.push_back(0x00);
    const auto trailing = gpsk::decode_gpsk4(g4raw);
    CHECK(!trailing.ok);
    CHECK(trailing.error == gpsk::Error::TrailingBytes);
}

void test_cross_stage_replay() {
    Handshake h = make_handshake();
    const auto g1 = h.server.start();
    CHECK(g1.ok);
    const auto g2 = h.client.handle_gpsk1(g1.value);
    CHECK(g2.ok);
    const auto g3 = h.server.handle_gpsk2(g2.value);
    CHECK(g3.ok);

    const auto replay = h.server.handle_gpsk2(g2.value);
    CHECK(!replay.ok);
    CHECK(h.server.last_error() == gpsk::Error::UnexpectedMessage);
    CHECK(h.server.state() == gpsk::SessionState::Failed);
    CHECK(keys_are_zero(h.server.keys()));

    const auto g4 = h.client.handle_gpsk3(g3.value);
    CHECK(g4.ok);
    CHECK(h.client.completed());
    const auto client_replay = h.client.handle_gpsk3(g3.value);
    CHECK(!client_replay.ok);
    CHECK(h.client.last_error() == gpsk::Error::UnexpectedMessage);
    CHECK(keys_are_zero(h.client.keys()));

    Handshake h2 = make_handshake();
    const auto h2g1 = h2.server.start();
    CHECK(h2g1.ok);
    const auto h2g2 = h2.client.handle_gpsk1(h2g1.value);
    CHECK(h2g2.ok);
    const auto h2g3 = h2.server.handle_gpsk2(h2g2.value);
    CHECK(h2g3.ok);
    const auto h2g4 = h2.client.handle_gpsk3(h2g3.value);
    CHECK(h2g4.ok);
    CHECK(h2.server.handle_gpsk4(h2g4.value).ok);
    CHECK(h2.server.completed());
    const auto g4_replay = h2.server.handle_gpsk4(h2g4.value);
    CHECK(!g4_replay.ok);
    CHECK(h2.server.last_error() == gpsk::Error::UnexpectedMessage);
    CHECK(keys_are_zero(h2.server.keys()));
}

void test_identity_mismatch() {
    Handshake h = make_handshake();
    const auto g1 = h.server.start();
    CHECK(g1.ok);
    const auto g2 = h.client.handle_gpsk1(g1.value);
    CHECK(g2.ok);
    const auto parsed = gpsk::decode_gpsk2(g2.value);
    CHECK(parsed.ok);
    auto tampered = parsed.value;
    tampered.id_server = gpsk::Bytes{'o', 't', 'h', 'e', 'r'};
    const auto encoded = gpsk::encode_gpsk2(tampered);
    CHECK(encoded.ok);
    CHECK(!h.server.handle_gpsk2(encoded.value).ok);
    CHECK(h.server.last_error() == gpsk::Error::IdentityMismatch);
    CHECK(keys_are_zero(h.server.keys()));
}

void test_nonce_echo_mismatch() {
    Handshake h = make_handshake();
    const auto g1 = h.server.start();
    CHECK(g1.ok);
    const auto g2 = h.client.handle_gpsk1(g1.value);
    CHECK(g2.ok);
    const auto parsed = gpsk::decode_gpsk2(g2.value);
    CHECK(parsed.ok);
    auto tampered = parsed.value;
    tampered.rand_server[0] ^= 0x01U;
    const auto encoded = gpsk::encode_gpsk2(tampered);
    CHECK(encoded.ok);
    CHECK(!h.server.handle_gpsk2(encoded.value).ok);
    CHECK(h.server.last_error() == gpsk::Error::NonceMismatch);
    CHECK(keys_are_zero(h.server.keys()));
}

void run(const char* name, void (*fn)()) {
    const int before = failures;
    std::cout << "[ RUN      ] " << name << "\n";
    fn();
    if (failures == before) {
        std::cout << "[       OK ] " << name << "\n";
    } else {
        std::cout << "[  FAILED  ] " << name << "\n";
    }
}

} // namespace

int main() {
    run("AES-128 FIPS-197 vector", test_aes_vectors);
    run("AES-CMAC-128 RFC 4493 vectors", test_cmac_vectors);
    run("GKDF-128 counter construction", test_gkdf_structure);
    run("Big-endian wire layouts", test_wire_layouts);
    run("Complete GPSK-1..4 handshake", test_full_handshake);
    run("Ciphersuite list downgrade blocked", test_ciphersuite_list_downgrade_blocked);
    run("Selected ciphersuite policy blocked", test_selected_suite_policy_blocked);
    run("GPSK-2 MAC tamper blocked", test_mac_tamper_gpsk2);
    run("GPSK-2 payload covered by MAC", test_payload_is_covered_by_mac);
    run("GPSK-3 MAC tamper blocked", test_mac_tamper_gpsk3);
    run("GPSK-4 MAC tamper blocked", test_mac_tamper_gpsk4);
    run("Random reflection blocked", test_random_reflection_blocked);
    run("Client random reflection blocked", test_client_random_reflection_blocked);
    run("Empty identity and lengths", test_empty_identity_and_lengths);
    run("Oversized payload and bounds", test_oversized_payload_and_bounds);
    run("Cross-stage replay blocked", test_cross_stage_replay);
    run("Identity mismatch blocked", test_identity_mismatch);
    run("Server nonce echo mismatch blocked", test_nonce_echo_mismatch);

    if (failures != 0) {
        std::cerr << failures << " test check(s) failed\n";
        return 1;
    }
    std::cout << "All tests passed\n";
    return 0;
}
