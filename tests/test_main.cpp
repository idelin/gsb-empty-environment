#include "wg/cookie.hpp"
#include "wg/crypto_reference.hpp"
#include "wg/handshake.hpp"
#include "wg/noise.hpp"
#include "wg/replay.hpp"
#include "wg/session.hpp"
#include "wg/tai64n.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <set>
#include <string>
#include <vector>

namespace {

using wg::Key;
using wg::StaticKeyPair;

int g_failures = 0;

void check(bool condition, const char* expression, const char* file,
           int line) {
    if (!condition) {
        std::cerr << file << ":" << line << ": CHECK failed: " << expression
                  << "\n";
        ++g_failures;
    }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)

std::uint8_t hex_nibble(char character) {
    if (character >= '0' && character <= '9') {
        return static_cast<std::uint8_t>(character - '0');
    }
    if (character >= 'a' && character <= 'f') {
        return static_cast<std::uint8_t>(character - 'a' + 10);
    }
    if (character >= 'A' && character <= 'F') {
        return static_cast<std::uint8_t>(character - 'A' + 10);
    }
    return 0;
}

std::vector<std::uint8_t> from_hex(const char* text) {
    const std::size_t length = std::strlen(text);
    std::vector<std::uint8_t> bytes(length / 2U);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        bytes[i] = static_cast<std::uint8_t>(
            (hex_nibble(text[2U * i]) << 4U) |
            hex_nibble(text[2U * i + 1U]));
    }
    return bytes;
}

Key key_from_hex(const char* text) {
    const std::vector<std::uint8_t> bytes = from_hex(text);
    Key key{};
    std::memcpy(key.data(), bytes.data(),
                (bytes.size() < key.size()) ? bytes.size() : key.size());
    return key;
}

Key filled_key(std::uint8_t value) {
    Key key{};
    key.fill(value);
    return key;
}

StaticKeyPair key_pair(const wg::Dh25519& dh, std::uint8_t fill) {
    StaticKeyPair pair;
    pair.private_key = filled_key(fill);
    CHECK(dh.public_key(pair.public_key, pair.private_key));
    return pair;
}

void test_blake2s() {
    wg::ReferenceHash hash;
    const char message[] = "abc";
    wg::Hash digest{};
    hash.hash(digest.data(),
              reinterpret_cast<const std::uint8_t*>(message), 3);
    const std::vector<std::uint8_t> expected = from_hex(
        "508c5e8c327c14e2e1a72ba34eeb452f"
        "37458b209ed63a294d999b4c86675982");
    CHECK(std::memcmp(digest.data(), expected.data(), digest.size()) == 0);
}

void test_x25519() {
    wg::ReferenceDh dh;
    const Key alice_private = key_from_hex(
        "77076d0a7318a57d3c16c17251b26645"
        "df4c2f87ebc0992ab177fba51db92c2a");
    const Key alice_public = key_from_hex(
        "8520f0098930a754748b7ddcb43ef75a"
        "0dbf3a0d26381af4eba4a98eaa9b4e6a");
    const Key bob_private = key_from_hex(
        "5dab087e624a8a4b79e17f8b83800ee6"
        "6f3bb1292618b6fd1c2f8b27ff88e0eb");
    const Key bob_public = key_from_hex(
        "de9edb7d7b7dc1b4d35b61c2ece43537"
        "3f8343c85b78674dadfc7e146f882b4f");
    const Key shared_expected = key_from_hex(
        "4a5d9d5ba4ce2de1728e3bf480350f25"
        "e07e21c947d19e3376f09b3c1e161742");

    Key generated{};
    CHECK(dh.public_key(generated, alice_private));
    CHECK(generated == alice_public);
    CHECK(dh.public_key(generated, bob_private));
    CHECK(generated == bob_public);

    Key shared{};
    CHECK(dh.shared_secret(shared, alice_private, bob_public));
    CHECK(shared == shared_expected);
    CHECK(dh.shared_secret(shared, bob_private, alice_public));
    CHECK(shared == shared_expected);
}

void test_chacha20poly1305_vector() {
    const Key key = key_from_hex(
        "808182838485868788898a8b8c8d8e8f"
        "909192939495969798999a9b9c9d9e9f");
    const std::vector<std::uint8_t> nonce = from_hex(
        "070000004041424344454647");
    const std::vector<std::uint8_t> aad = from_hex(
        "50515253c0c1c2c3c4c5c6c7");
    const std::string text =
        "Ladies and Gentlemen of the class of '99: If I could offer you "
        "only one tip for the future, sunscreen would be it.";
    const std::vector<std::uint8_t> plaintext(text.begin(), text.end());
    const std::vector<std::uint8_t> expected = from_hex(
        "d31a8d34648e60db7b86afbc53ef7ec2"
        "a4aded51296e08fea9e2b5a736ee62d6"
        "3dbea45e8ca9671282fafb69da92728b"
        "1a71de0a9e060b2905d6a5b67ecd3b36"
        "92ddbd7f2d778b8c9803aee328091b58"
        "fab324e4fad675945585808b4831d7bc"
        "3ff4def08e4b7a9de576d26586cec64b"
        "6116"
        "1ae10b594f09e26a7e902ecbd0600691");

    std::vector<std::uint8_t> sealed(plaintext.size() + wg::kTagSize, 0);
    wg::chacha20poly1305_seal_raw(
        sealed.data(), key.data(), nonce.data(), aad.data(), aad.size(),
        plaintext.data(), plaintext.size());
    CHECK(sealed == expected);

    std::vector<std::uint8_t> opened(plaintext.size(), 0);
    CHECK(wg::chacha20poly1305_open_raw(
        opened.data(), key.data(), nonce.data(), aad.data(), aad.size(),
        sealed.data(), sealed.size()));
    CHECK(opened == plaintext);

    sealed.back() ^= 0x01U;
    CHECK(!wg::chacha20poly1305_open_raw(
        opened.data(), key.data(), nonce.data(), aad.data(), aad.size(),
        sealed.data(), sealed.size()));
}

void test_poly1305_vector() {
    const Key key = key_from_hex(
        "85d6be7857556d337f4452fe42d506a8"
        "0103808afb0db2fd4abff6af4149f51b");
    const std::string text = "Cryptographic Forum Research Group";
    const std::vector<std::uint8_t> message(text.begin(), text.end());
    const std::vector<std::uint8_t> expected =
        from_hex("a8061dc1305136c6c22b8baf0c0127a9");
    wg::Mac tag{};
    wg::poly1305_auth_raw(tag.data(), key.data(), message.data(),
                          message.size());
    CHECK(std::memcmp(tag.data(), expected.data(), tag.size()) == 0);
}

void test_xchacha20poly1305() {
    wg::ReferenceAead aead;
    Key key = filled_key(0x42);
    std::array<std::uint8_t, 24> nonce{};
    for (std::size_t i = 0; i < nonce.size(); ++i) {
        nonce[i] = static_cast<std::uint8_t>(i + 1U);
    }
    const std::string text = "cookie reply payload";
    const std::vector<std::uint8_t> plaintext(text.begin(), text.end());
    std::vector<std::uint8_t> sealed(plaintext.size() + wg::kTagSize, 0);
    aead.xseal(sealed.data(), key, nonce.data(), nullptr, 0,
               plaintext.data(), plaintext.size());
    std::vector<std::uint8_t> opened(plaintext.size(), 0);
    CHECK(aead.xopen(opened.data(), key, nonce.data(), nullptr, 0,
                     sealed.data(), sealed.size()));
    CHECK(opened == plaintext);
    sealed[0] ^= 0x80U;
    CHECK(!aead.xopen(opened.data(), key, nonce.data(), nullptr, 0,
                      sealed.data(), sealed.size()));
}

void test_tai64n_and_cache() {
    const wg::Tai64n epoch = wg::tai64n_from_unix(0, 1);
    const std::vector<std::uint8_t> expected =
        from_hex("400000000000000a00000001");
    CHECK(std::memcmp(epoch.data(), expected.data(), epoch.size()) == 0);

    const wg::Tai64n later = wg::tai64n_from_unix(1, 0);
    const wg::Tai64n earlier_nanos = wg::tai64n_from_unix(5, 1);
    const wg::Tai64n later_nanos = wg::tai64n_from_unix(5, 2);
    CHECK(wg::compare_tai64n(epoch, later) < 0);
    CHECK(wg::compare_tai64n(later, epoch) > 0);
    CHECK(wg::compare_tai64n(epoch, epoch) == 0);
    CHECK(wg::compare_tai64n(earlier_nanos, later_nanos) < 0);

    wg::Tai64nReplayCache cache;
    const Key peer_a = filled_key(0x11);
    const Key peer_b = filled_key(0x22);
    CHECK(cache.check_and_update(peer_a, epoch));
    CHECK(!cache.check_and_update(peer_a, epoch));
    CHECK(!cache.check_and_update(peer_a, wg::tai64n_from_unix(0, 0)));
    CHECK(cache.check_and_update(peer_a, later));
    CHECK(cache.check_and_update(peer_b, epoch));
}

void test_replay_window() {
    wg::ReplayWindow window;
    const std::uint64_t n = 100000;
    CHECK(window.accept(n));
    CHECK(window.accept(n - 2047U));
    CHECK(!window.accept(n - 2047U));
    CHECK(!window.accept(n - 2048U));
    CHECK(window.accept(n - 1U));
    CHECK(!window.accept(n));

    wg::ReplayWindow shifted;
    CHECK(shifted.accept(10));
    CHECK(shifted.accept(10 + 2047U));
    CHECK(!shifted.accept(10));
    CHECK(!shifted.accept(9));
    CHECK(shifted.accept(11));

    wg::ReplayWindow cleared;
    CHECK(cleared.accept(100));
    CHECK(cleared.accept(100 + 2048U));
    CHECK(!cleared.accept(100));
    CHECK(!cleared.accept(99));
    CHECK(cleared.accept(101));
    CHECK(cleared.accept(2147));

    wg::ReplayWindow word_boundary;
    CHECK(word_boundary.accept(2048));
    CHECK(word_boundary.accept(1));
    CHECK(!word_boundary.accept(0));
    CHECK(word_boundary.accept(2));

    wg::ReplayWindow huge;
    CHECK(huge.accept(1));
    CHECK(huge.accept(1 + 1000000U));
    CHECK(!huge.accept(500000));
    CHECK(huge.accept(1 + 1000000U - 1U));

    wg::ReplayWindow top;
    const std::uint64_t maximum =
        std::numeric_limits<std::uint64_t>::max();
    CHECK(top.accept(maximum - 10U));
    CHECK(top.accept(maximum));
    CHECK(top.accept(maximum - 2047U));
    CHECK(!top.accept(maximum - 2048U));
    CHECK(!top.accept(maximum));
}

void test_replay_window_model() {
    wg::ReplayWindow window;
    std::set<std::uint64_t> seen;
    bool initialized = false;
    std::uint64_t highest = 0;
    std::uint64_t random_state = 0x123456789ABCDEF0ULL;

    auto next_random = [&random_state]() {
        random_state = random_state * 6364136223846793005ULL +
                       1442695040888963407ULL;
        return random_state;
    };

    for (int iteration = 0; iteration < 5000; ++iteration) {
        std::uint64_t candidate = 0;
        switch (next_random() % 7U) {
            case 0:
                candidate = highest + 1U;
                break;
            case 1:
                candidate = highest + 2047U;
                break;
            case 2:
                candidate = highest + 2048U;
                break;
            case 3:
                candidate = (highest > 0) ? highest - 1U : 0;
                break;
            case 4:
                candidate = (highest >= 2047U) ? highest - 2047U : 0;
                break;
            case 5:
                candidate = (highest >= 2048U) ? highest - 2048U : 0;
                break;
            default:
                candidate = next_random() % 50000U;
                break;
        }

        bool expected = true;
        if (initialized && candidate <= highest) {
            expected = (highest - candidate < 2048U) &&
                       (seen.find(candidate) == seen.end());
        }
        const bool actual = window.accept(candidate);
        CHECK(actual == expected);
        if (actual) {
            seen.insert(candidate);
            if (!initialized || candidate > highest) {
                highest = candidate;
            }
            initialized = true;
        }
    }
}

class CountingDh final : public wg::Dh25519 {
public:
    explicit CountingDh(const wg::Dh25519& inner) : inner_(inner) {}

    bool public_key(Key& out, const Key& private_key) const override {
        ++calls_;
        return inner_.public_key(out, private_key);
    }

    bool shared_secret(Key& out, const Key& private_key,
                       const Key& public_key) const override {
        ++calls_;
        return inner_.shared_secret(out, private_key, public_key);
    }

    int calls() const noexcept { return calls_; }

private:
    const wg::Dh25519& inner_;
    mutable int calls_ = 0;
};

struct Established {
    std::unique_ptr<wg::TransportSession> initiator;
    std::unique_ptr<wg::TransportSession> responder;
};

Established establish(wg::ReferenceCrypto& initiator_crypto,
                      wg::ReferenceCrypto& responder_crypto,
                      const StaticKeyPair& initiator_keys,
                      const StaticKeyPair& responder_keys,
                      const Key& psk, std::uint64_t now_ms,
                      wg::HandshakeResponder** responder_out = nullptr,
                      wg::HandshakeInitiator** initiator_out = nullptr) {
    auto initiator = std::make_unique<wg::HandshakeInitiator>(
        initiator_crypto.suite(), initiator_keys, responder_keys.public_key,
        psk);
    auto responder = std::make_unique<wg::HandshakeResponder>(
        responder_crypto.suite(), responder_keys, initiator_keys.public_key,
        psk, now_ms);

    const wg::Tai64n timestamp = wg::tai64n_from_unix(1700000000U, 1234U);
    const std::vector<std::uint8_t> initiation =
        initiator->create_initiation(0x11223344U, timestamp);
    CHECK(!initiation.empty());
    const wg::SourceEndpoint source = wg::SourceEndpoint::ipv4(
        std::array<std::uint8_t, 4>{192, 0, 2, 10}, 51820);
    wg::HandshakeResult response =
        responder->handle_initiation(initiation, source, now_ms);
    CHECK(response.status == wg::HandshakeStatus::Accepted);
    Established established;
    established.responder = std::move(response.session);
    if (response.status == wg::HandshakeStatus::Accepted) {
        established.initiator =
            initiator->handle_response(response.packet, now_ms);
    }
    CHECK(established.initiator != nullptr);
    CHECK(established.responder != nullptr);

    if (responder_out != nullptr) {
        *responder_out = responder.release();
    }
    if (initiator_out != nullptr) {
        *initiator_out = initiator.release();
    }
    return established;
}

void test_full_handshake_and_transport() {
    wg::ReferenceCrypto initiator_crypto(1);
    wg::ReferenceCrypto responder_crypto(2);
    const StaticKeyPair initiator_keys =
        key_pair(initiator_crypto.dh, 0x11);
    const StaticKeyPair responder_keys =
        key_pair(responder_crypto.dh, 0x22);
    const Key psk = filled_key(0xA5);
    const std::uint64_t now = 1000000;

    Established established =
        establish(initiator_crypto, responder_crypto, initiator_keys,
                  responder_keys, psk, now);
    if (!established.initiator || !established.responder) {
        return;
    }

    const std::vector<std::uint8_t> payload = {1, 2, 3, 4, 5, 6};
    const std::vector<std::uint8_t> packet =
        established.initiator->encrypt(payload, now + 10U);
    CHECK(!packet.empty());
    CHECK(wg::message_type(packet) == wg::kMessageTransport);

    std::vector<std::uint8_t> plaintext;
    CHECK(established.responder->decrypt(packet, now + 10U, plaintext));
    CHECK(plaintext == payload);
    CHECK(!established.responder->decrypt(packet, now + 10U, plaintext));

    const std::vector<std::uint8_t> reverse = {9, 8, 7};
    const std::vector<std::uint8_t> reverse_packet =
        established.responder->encrypt(reverse, now + 20U);
    CHECK(established.initiator->decrypt(reverse_packet, now + 20U,
                                        plaintext));
    CHECK(plaintext == reverse);
}

void test_wrong_psk() {
    wg::ReferenceCrypto initiator_crypto(3);
    wg::ReferenceCrypto responder_crypto(4);
    const StaticKeyPair initiator_keys =
        key_pair(initiator_crypto.dh, 0x33);
    const StaticKeyPair responder_keys =
        key_pair(responder_crypto.dh, 0x44);
    const Key psk_a = filled_key(0x01);
    const Key psk_b = filled_key(0x02);
    const std::uint64_t now = 2000000;

    wg::HandshakeInitiator initiator(
        initiator_crypto.suite(), initiator_keys,
        responder_keys.public_key, psk_a);
    wg::HandshakeResponder responder(
        responder_crypto.suite(), responder_keys,
        initiator_keys.public_key, psk_b, now);

    const std::vector<std::uint8_t> initiation =
        initiator.create_initiation(7, wg::tai64n_from_unix(1700000100U, 5U));
    wg::HandshakeResult result = responder.handle_initiation(
        initiation, wg::SourceEndpoint::ipv4({{127, 0, 0, 1}}, 12345), now);
    CHECK(result.status == wg::HandshakeStatus::Accepted);
    CHECK(result.session != nullptr);
    CHECK(initiator.handle_response(result.packet, now) == nullptr);
}

void test_handshake_replay_and_timestamp() {
    wg::ReferenceCrypto initiator_crypto(5);
    wg::ReferenceCrypto responder_crypto(6);
    const StaticKeyPair initiator_keys =
        key_pair(initiator_crypto.dh, 0x55);
    const StaticKeyPair responder_keys =
        key_pair(responder_crypto.dh, 0x66);
    const Key psk = filled_key(0x77);
    const std::uint64_t now = 3000000;

    wg::HandshakeInitiator initiator(
        initiator_crypto.suite(), initiator_keys, responder_keys.public_key,
        psk);
    wg::HandshakeResponder responder(
        responder_crypto.suite(), responder_keys, initiator_keys.public_key,
        psk, now);
    const wg::SourceEndpoint source =
        wg::SourceEndpoint::ipv4({{198, 51, 100, 7}}, 40000);

    const wg::Tai64n first = wg::tai64n_from_unix(1700001000U, 10U);
    const std::vector<std::uint8_t> packet1 =
        initiator.create_initiation(10, first);
    std::vector<std::uint8_t> bad_mac1 = packet1;
    bad_mac1[40] ^= 0x01U;
    wg::HandshakeResult bad_mac1_result =
        responder.handle_initiation(bad_mac1, source, now);
    CHECK(bad_mac1_result.status == wg::HandshakeStatus::Drop);
    CHECK(bad_mac1_result.session == nullptr);

    wg::HandshakeResult result1 =
        responder.handle_initiation(packet1, source, now);
    CHECK(result1.status == wg::HandshakeStatus::Accepted);

    wg::HandshakeResult replay =
        responder.handle_initiation(packet1, source, now + 1U);
    CHECK(replay.status == wg::HandshakeStatus::Drop);
    CHECK(replay.session == nullptr);

    const std::vector<std::uint8_t> packet2 =
        initiator.create_initiation(11, first);
    wg::HandshakeResult equal_time =
        responder.handle_initiation(packet2, source, now + 2U);
    CHECK(equal_time.status == wg::HandshakeStatus::Drop);

    const wg::Tai64n second = wg::tai64n_from_unix(1700001001U, 0U);
    const std::vector<std::uint8_t> packet3 =
        initiator.create_initiation(12, second);
    wg::HandshakeResult accepted =
        responder.handle_initiation(packet3, source, now + 3U);
    CHECK(accepted.status == wg::HandshakeStatus::Accepted);

    wg::HandshakeResult old_replay =
        responder.handle_initiation(packet1, source, now + 4U);
    CHECK(old_replay.status == wg::HandshakeStatus::Drop);
}

void test_high_load_cookie() {
    wg::ReferenceCrypto initiator_crypto(7);
    wg::ReferenceCrypto responder_crypto(8);
    const StaticKeyPair initiator_keys =
        key_pair(initiator_crypto.dh, 0x88);
    const StaticKeyPair responder_keys =
        key_pair(responder_crypto.dh, 0x99);
    const Key psk = filled_key(0xCC);
    const std::uint64_t now = 4000000;
    const wg::SourceEndpoint source =
        wg::SourceEndpoint::ipv4({{203, 0, 113, 9}}, 33333);

    CountingDh counting_dh(responder_crypto.dh);
    wg::CryptoSuite responder_suite = responder_crypto.suite();
    responder_suite.dh = &counting_dh;

    wg::HandshakeInitiator initiator(
        initiator_crypto.suite(), initiator_keys, responder_keys.public_key,
        psk);
    wg::HandshakeResponder responder(
        responder_suite, responder_keys, initiator_keys.public_key, psk,
        now);
    responder.set_high_load(true);

    const std::vector<std::uint8_t> no_cookie_packet =
        initiator.create_initiation(21, wg::tai64n_from_unix(1700002000U, 1U));
    wg::HandshakeResult cookie_result =
        responder.handle_initiation(no_cookie_packet, source, now);
    CHECK(cookie_result.status == wg::HandshakeStatus::CookieReply);
    CHECK(cookie_result.session == nullptr);
    CHECK(cookie_result.packet.size() == wg::kCookieReplySize);
    CHECK(wg::message_type(cookie_result.packet) == wg::kMessageCookieReply);
    CHECK(counting_dh.calls() == 0);

    std::vector<std::uint8_t> bad_cookie_reply = cookie_result.packet;
    bad_cookie_reply.back() ^= 0x01U;
    CHECK(!initiator.handle_cookie_reply(bad_cookie_reply));
    CHECK(initiator.handle_cookie_reply(cookie_result.packet));
    CHECK(initiator.has_cookie());

    const std::vector<std::uint8_t> with_cookie_packet =
        initiator.retransmit_initiation();
    CHECK(!with_cookie_packet.empty());
    wg::HandshakeResult accepted =
        responder.handle_initiation(with_cookie_packet, source, now + 1U);
    CHECK(accepted.status == wg::HandshakeStatus::Accepted);
    CHECK(accepted.session != nullptr);
    CHECK(counting_dh.calls() > 0);

    auto initiator_session =
        initiator.handle_response(accepted.packet, now + 1U);
    CHECK(initiator_session != nullptr);
    if (initiator_session && accepted.session) {
        const std::vector<std::uint8_t> payload = {0xAA, 0xBB};
        const std::vector<std::uint8_t> packet =
            initiator_session->encrypt(payload, now + 2U);
        std::vector<std::uint8_t> plaintext;
        CHECK(accepted.session->decrypt(packet, now + 2U, plaintext));
        CHECK(plaintext == payload);
    }
}

void test_cookie_rotation_and_binding() {
    wg::ReferenceCrypto crypto(9);
    const StaticKeyPair keys = key_pair(crypto.dh, 0xAB);
    const wg::SourceEndpoint endpoint_a =
        wg::SourceEndpoint::ipv4({{192, 0, 2, 1}}, 5000);
    const wg::SourceEndpoint endpoint_b =
        wg::SourceEndpoint::ipv4({{192, 0, 2, 1}}, 5001);
    const std::uint64_t base = 1000;
    wg::CookieChecker checker(crypto.suite(), keys.public_key, base);
    const std::uint64_t initial_generation = checker.generation();

    const wg::Mac cookie1 = checker.cookie_for(endpoint_a, base);
    const wg::Mac cookie_still = checker.cookie_for(
        endpoint_a, base + wg::kCookieRotationMs - 1U);
    CHECK(cookie1 == cookie_still);
    CHECK(checker.generation() == initial_generation);

    const wg::Mac cookie2 = checker.cookie_for(
        endpoint_a, base + wg::kCookieRotationMs);
    CHECK(cookie1 != cookie2);
    CHECK(checker.generation() == initial_generation + 1U);

    const wg::Mac cookie_other_endpoint =
        checker.cookie_for(endpoint_b, base + wg::kCookieRotationMs);
    CHECK(cookie2 != cookie_other_endpoint);

    std::array<std::uint8_t, wg::kInitiationSize> packet{};
    wg::write_u32_le(packet.data(), wg::kMessageInitiation);
    const wg::Mac mac2 =
        wg::compute_mac2(*crypto.suite().hash, cookie2,
                         wg::ByteSpan(packet.data(),
                                      wg::kInitiationMac2Offset));
    std::memcpy(packet.data() + wg::kInitiationMac2Offset, mac2.data(),
                mac2.size());
    CHECK(checker.verify_mac2(
        wg::ByteSpan(packet.data(), packet.size()),
        wg::kInitiationMac2Offset, endpoint_a,
        base + wg::kCookieRotationMs));
    CHECK(!checker.verify_mac2(
        wg::ByteSpan(packet.data(), packet.size()),
        wg::kInitiationMac2Offset, endpoint_b,
        base + wg::kCookieRotationMs));
    CHECK(!checker.verify_mac2(
        wg::ByteSpan(packet.data(), packet.size()),
        wg::kInitiationMac2Offset, endpoint_a,
        base + (2U * wg::kCookieRotationMs)));
}

void test_transport_out_of_order_and_tamper() {
    wg::ReferenceCrypto initiator_crypto(10);
    wg::ReferenceCrypto responder_crypto(11);
    const StaticKeyPair initiator_keys =
        key_pair(initiator_crypto.dh, 0xBA);
    const StaticKeyPair responder_keys =
        key_pair(responder_crypto.dh, 0xBB);
    const Key psk = filled_key(0xBC);
    const std::uint64_t now = 5000000;

    Established established =
        establish(initiator_crypto, responder_crypto, initiator_keys,
                  responder_keys, psk, now);
    if (!established.initiator || !established.responder) {
        return;
    }

    std::vector<std::vector<std::uint8_t>> packets;
    for (std::uint8_t i = 0; i < 5; ++i) {
        const std::vector<std::uint8_t> payload = {i, static_cast<std::uint8_t>(
                                                          i + 10U)};
        packets.push_back(established.initiator->encrypt(payload, now));
        CHECK(!packets.back().empty());
    }

    std::vector<std::uint8_t> plaintext;
    CHECK(established.responder->decrypt(packets[4], now, plaintext));
    CHECK(established.responder->decrypt(packets[2], now, plaintext));
    CHECK(!established.responder->decrypt(packets[2], now, plaintext));
    CHECK(established.responder->decrypt(packets[0], now, plaintext));
    CHECK(established.responder->decrypt(packets[1], now, plaintext));

    const std::vector<std::uint8_t> next_payload = {0xDE, 0xAD, 0xBE, 0xEF};
    const std::vector<std::uint8_t> valid =
        established.initiator->encrypt(next_payload, now);
    std::vector<std::uint8_t> tampered = valid;
    tampered.back() ^= 0x01U;
    CHECK(!established.responder->decrypt(tampered, now, plaintext));
    CHECK(established.responder->decrypt(valid, now, plaintext));
    CHECK(plaintext == next_payload);

    const std::vector<std::uint8_t> high_counter_frame =
        established.initiator->encrypt(next_payload, now);
    std::vector<std::uint8_t> forged_high = high_counter_frame;
    wg::write_u64_le(forged_high.data() + 8U,
                     wg::TransportSession::kRejectAfterMessages);
    CHECK(!established.responder->decrypt(forged_high, now, plaintext));
    CHECK(!established.responder->key_material_cleared());
    CHECK(established.responder->is_valid(now));
}

void test_handshake_forged_response_does_not_poison_state() {
    wg::ReferenceCrypto initiator_crypto(12);
    wg::ReferenceCrypto responder_crypto(13);
    const StaticKeyPair initiator_keys =
        key_pair(initiator_crypto.dh, 0xCD);
    const StaticKeyPair responder_keys =
        key_pair(responder_crypto.dh, 0xCE);
    const Key psk = filled_key(0xCF);
    const std::uint64_t now = 6000000;

    wg::HandshakeInitiator initiator(
        initiator_crypto.suite(), initiator_keys, responder_keys.public_key,
        psk);
    wg::HandshakeResponder responder(
        responder_crypto.suite(), responder_keys, initiator_keys.public_key,
        psk, now);
    const wg::SourceEndpoint source =
        wg::SourceEndpoint::ipv4({{198, 51, 100, 20}}, 44444);
    const std::vector<std::uint8_t> initiation =
        initiator.create_initiation(31, wg::tai64n_from_unix(1700003000U, 1U));
    wg::HandshakeResult result =
        responder.handle_initiation(initiation, source, now);
    CHECK(result.status == wg::HandshakeStatus::Accepted);

    std::vector<std::uint8_t> forged = result.packet;
    forged[44] ^= 0x01U;
    const wg::Mac mac1 = wg::compute_mac1(
        *initiator_crypto.suite().hash, initiator_keys.public_key,
        wg::ByteSpan(forged.data(), wg::kResponseMac1Offset));
    std::memcpy(forged.data() + wg::kResponseMac1Offset, mac1.data(),
                mac1.size());
    CHECK(initiator.handle_response(forged, now) == nullptr);
    CHECK(initiator.pending());

    auto session = initiator.handle_response(result.packet, now);
    CHECK(session != nullptr);
}

void test_timeout_clears_keys() {
    wg::ReferenceCrypto initiator_crypto(14);
    wg::ReferenceCrypto responder_crypto(15);
    const StaticKeyPair initiator_keys =
        key_pair(initiator_crypto.dh, 0xD1);
    const StaticKeyPair responder_keys =
        key_pair(responder_crypto.dh, 0xD2);
    const Key psk = filled_key(0xD3);
    const std::uint64_t now = 7000000;

    Established established =
        establish(initiator_crypto, responder_crypto, initiator_keys,
                  responder_keys, psk, now);
    if (!established.initiator || !established.responder) {
        return;
    }
    CHECK(established.initiator->is_valid(
        now + wg::TransportSession::kRejectAfterTimeMs - 1U));
    CHECK(!established.initiator->is_valid(
        now + wg::TransportSession::kRejectAfterTimeMs));
    CHECK(established.initiator->key_material_cleared());
    const std::vector<std::uint8_t> payload = {1};
    CHECK(established.initiator
              ->encrypt(payload,
                        now + wg::TransportSession::kRejectAfterTimeMs)
              .empty());

    CHECK(established.responder->is_valid(now + 100U));
    CHECK(!established.responder->is_valid(
        now + wg::TransportSession::kRejectAfterTimeMs));
    CHECK(established.responder->key_material_cleared());
}

void test_message_limit_clears_keys() {
    wg::ReferenceCrypto initiator_crypto(16);
    wg::ReferenceCrypto responder_crypto(17);
    const StaticKeyPair initiator_keys =
        key_pair(initiator_crypto.dh, 0xE1);
    const StaticKeyPair responder_keys =
        key_pair(responder_crypto.dh, 0xE2);
    const Key psk = filled_key(0xE3);
    const std::uint64_t now = 8000000;

    Established established =
        establish(initiator_crypto, responder_crypto, initiator_keys,
                  responder_keys, psk, now);
    if (!established.initiator || !established.responder) {
        return;
    }
    established.initiator->set_counters_for_testing(
        wg::TransportSession::kRejectAfterMessages - 1U, 0);
    const std::vector<std::uint8_t> payload = {0x55};
    const std::vector<std::uint8_t> last =
        established.initiator->encrypt(payload, now);
    CHECK(!last.empty());
    CHECK(established.initiator->key_material_cleared());
    CHECK(established.initiator->encrypt(payload, now).empty());

    std::vector<std::uint8_t> plaintext;
    CHECK(established.responder->decrypt(last, now, plaintext));
    CHECK(plaintext == payload);
    CHECK(established.responder->key_material_cleared());
}

}  // namespace

int main() {
    test_blake2s();
    test_x25519();
    test_poly1305_vector();
    test_chacha20poly1305_vector();
    test_xchacha20poly1305();
    test_tai64n_and_cache();
    test_replay_window();
    test_replay_window_model();
    test_full_handshake_and_transport();
    test_wrong_psk();
    test_handshake_replay_and_timestamp();
    test_high_load_cookie();
    test_cookie_rotation_and_binding();
    test_transport_out_of_order_and_tamper();
    test_handshake_forged_response_does_not_poison_state();
    test_timeout_clears_keys();
    test_message_limit_clears_keys();

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "all tests passed\n";
    return 0;
}
