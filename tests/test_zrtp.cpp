#include <cstdint>
#include <cstring>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

#include "zrtp/zrtp.hpp"

namespace {

int failures = 0;

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << ": "      \
                      << #condition << "\n";                                 \
            ++failures;                                                      \
        }                                                                    \
    } while (false)

#define CHECK_OK(expression) CHECK((expression).ok())
#define CHECK_ERR(expression, expected) CHECK((expression).code() == (expected))

zrtp::Bytes bytes_of(const std::string& text) {
    return zrtp::Bytes(text.begin(), text.end());
}

zrtp::Digest digest_from(std::uint8_t seed) {
    zrtp::Digest digest{};
    for (std::size_t i = 0; i < digest.size(); ++i) {
        digest[i] = static_cast<std::uint8_t>(seed + i * 7u);
    }
    return digest;
}

zrtp::Zid zid_from(std::uint8_t seed) {
    zrtp::Zid zid{};
    for (std::size_t i = 0; i < zid.size(); ++i) {
        zid[i] = static_cast<std::uint8_t>(seed + i * 11u);
    }
    return zid;
}

zrtp::Result<zrtp::Packet> seal(zrtp::MessageType type, zrtp::Bytes payload,
                                zrtp::ByteView key, std::uint16_t sequence = 1) {
    if (payload.size() < 8) {
        return zrtp::Result<zrtp::Packet>::failure(
            zrtp::ErrorCode::MalformedMessage, "test payload lacks MAC field");
    }
    auto first = zrtp::build_packet(sequence, 0x01020304u, type, payload);
    if (!first) return zrtp::Result<zrtp::Packet>(first.error());
    auto parsed = zrtp::parse_packet(first.value());
    if (!parsed) return zrtp::Result<zrtp::Packet>(parsed.error());

    zrtp::Bytes covered(parsed.value().message.begin(),
                        parsed.value().message.end() - 8);
    const zrtp::Digest digest =
        zrtp::hmac_sha256(key, zrtp::ByteView(covered));
    const zrtp::Mac mac = zrtp::mac8(digest);
    std::copy(mac.begin(), mac.end(), payload.end() - 8);
    auto second = zrtp::build_packet(sequence, 0x01020304u, type, payload);
    if (!second) return zrtp::Result<zrtp::Packet>(second.error());
    return zrtp::parse_packet(second.value());
}

zrtp::Result<zrtp::Packet> hello_packet(
    const zrtp::Zid& zid, const zrtp::Digest& h3, zrtp::ByteView mac_key,
    std::uint16_t sequence) {
    zrtp::HelloMessage hello;
    hello.version = "1.10";
    hello.client_id = "ZRTP-verifier-01";
    hello.h3 = h3;
    hello.zid = zid;
    hello.hash_algorithms = {"S256"};
    hello.cipher_algorithms = {"AES3", "AES1"};
    hello.auth_tag_algorithms = {"HS32"};
    hello.key_agreement_algorithms = {"DH3k"};
    hello.sas_algorithms = {"B32 "};
    return seal(zrtp::MessageType::Hello, zrtp::build_hello_payload(hello),
                mac_key, sequence);
}

zrtp::Result<zrtp::Packet> dh_packet(
    zrtp::MessageType type, const zrtp::Digest& h1,
    const zrtp::Bytes& public_value, const zrtp::Mac& rs1_id,
    const zrtp::Mac& rs2_id, zrtp::ByteView mac_key,
    std::uint16_t sequence) {
    zrtp::DhPartMessage dh;
    dh.h1 = h1;
    dh.public_value = public_value;
    dh.rs1_id = rs1_id;
    dh.rs2_id = rs2_id;
    dh.aux_secret_id = zrtp::Mac{1, 2, 3, 4, 5, 6, 7, 8};
    dh.pbx_secret_id = zrtp::Mac{9, 10, 11, 12, 13, 14, 15, 16};
    return seal(type, zrtp::build_dh_part_payload(dh), mac_key, sequence);
}

zrtp::Result<zrtp::Packet> commit_packet(
    const zrtp::Zid& zid, const zrtp::Digest& h2, const zrtp::Digest& hvi,
    zrtp::ByteView mac_key, std::uint16_t sequence) {
    zrtp::CommitMessage commit;
    commit.h2 = h2;
    commit.zid = zid;
    commit.hash_algorithm = "S256";
    commit.cipher_algorithm = "AES3";
    commit.auth_tag_algorithm = "HS32";
    commit.key_agreement_algorithm = "DH3k";
    commit.sas_algorithm = "B32 ";
    commit.hvi = hvi;
    return seal(zrtp::MessageType::Commit, zrtp::build_commit_payload(commit),
                mac_key, sequence);
}

zrtp::Result<zrtp::Packet> confirm_packet(
    zrtp::MessageType type, const zrtp::Digest& h0, zrtp::ByteView mac_key,
    std::uint16_t sequence) {
    zrtp::ConfirmMessage confirm;
    confirm.format = zrtp::ConfirmFormat::PlainVerification;
    confirm.has_hash_image = true;
    confirm.h0 = h0;
    confirm.flags_word = 0x02;
    confirm.cache_expiry = 3600;
    return seal(type, zrtp::build_confirm_payload(confirm), mac_key, sequence);
}

zrtp::Result<zrtp::Packet> rfc_confirm_packet(
    zrtp::MessageType type, const zrtp::Digest& h0, zrtp::ByteView zrtp_key,
    zrtp::ByteView mac_key, const std::array<std::uint8_t, 16>& iv,
    std::uint16_t sequence) {
    zrtp::Bytes plaintext;
    zrtp::append_bytes(plaintext, h0);
    zrtp::append_be32(plaintext, 0x02);
    zrtp::append_be32(plaintext, 3600);
    auto ciphertext = zrtp::aes_cfb128_encrypt(zrtp_key, iv,
                                                zrtp::ByteView(plaintext));
    if (!ciphertext) return zrtp::Result<zrtp::Packet>(ciphertext.error());
    const zrtp::Mac mac = zrtp::mac8(
        zrtp::hmac_sha256(mac_key, zrtp::ByteView(ciphertext.value())));
    zrtp::Bytes payload;
    zrtp::append_bytes(payload, mac);
    zrtp::append_bytes(payload, iv);
    zrtp::append_bytes(payload, ciphertext.value());
    auto built = zrtp::build_packet(sequence, 0x01020304u, type, payload);
    if (!built) return zrtp::Result<zrtp::Packet>(built.error());
    return zrtp::parse_packet(built.value());
}

struct BuiltHandshake {
    zrtp::Zid zid_i{};
    zrtp::Zid zid_r{};
    zrtp::Digest h0_i{};
    zrtp::Digest h1_i{};
    zrtp::Digest h2_i{};
    zrtp::Digest h3_i{};
    zrtp::Digest h0_r{};
    zrtp::Digest h1_r{};
    zrtp::Digest h2_r{};
    zrtp::Digest h3_r{};
    zrtp::Packet hello_i;
    zrtp::Packet hello_r;
    zrtp::Packet commit;
    zrtp::Packet dh1;
    zrtp::Packet dh2;
    zrtp::Packet confirm1;
    zrtp::Packet confirm2;
    bool ok = false;
    zrtp::Error error;
};

BuiltHandshake build_handshake(
    bool corrupt_hvi, bool wrong_initiator_secret_id,
    const std::optional<zrtp::Bytes>& retained_rs1 = std::nullopt) {
    BuiltHandshake result;
    result.zid_i = zid_from(0x41);
    result.zid_r = zid_from(0x71);
    result.h0_i = digest_from(0x11);
    result.h1_i = zrtp::sha256(result.h0_i);
    result.h2_i = zrtp::sha256(result.h1_i);
    result.h3_i = zrtp::sha256(result.h2_i);
    result.h0_r = digest_from(0x21);
    result.h1_r = zrtp::sha256(result.h0_r);
    result.h2_r = zrtp::sha256(result.h1_r);
    result.h3_r = zrtp::sha256(result.h2_r);

    zrtp::Bytes hello_r_payload;
    {
        zrtp::HelloMessage hello;
        hello.version = "1.10";
        hello.client_id = "ZRTP-verifier-02";
        hello.h3 = result.h3_r;
        hello.zid = result.zid_r;
        hello.hash_algorithms = {"S256"};
        hello.cipher_algorithms = {"AES3", "AES1"};
        hello.auth_tag_algorithms = {"HS32"};
        hello.key_agreement_algorithms = {"DH3k"};
        hello.sas_algorithms = {"B32 "};
        hello_r_payload = zrtp::build_hello_payload(hello);
    }

    zrtp::Mac rs1_i{};
    zrtp::Mac rs2_i{};
    zrtp::Mac rs1_r{};
    zrtp::Mac rs2_r{};
    if (retained_rs1) {
        const auto mac_i = zrtp::RetainedSecretCache::secret_id(
            zrtp::default_crypto(), *retained_rs1, true);
        const auto mac_r = zrtp::RetainedSecretCache::secret_id(
            zrtp::default_crypto(), *retained_rs1, false);
        if (!mac_i || !mac_r) {
            result.error = (mac_i ? mac_r : mac_i).error();
            return result;
        }
        rs1_i = mac_i.value();
        rs1_r = mac_r.value();
        if (wrong_initiator_secret_id) {
            rs1_i[0] ^= 0xFFu;
        }
    } else {
        rs1_i = zrtp::Mac{0x50, 1, 2, 3, 4, 5, 6, 7};
        rs1_r = zrtp::Mac{0x60, 1, 2, 3, 4, 5, 6, 7};
    }
    rs2_i = zrtp::Mac{0x70, 1, 2, 3, 4, 5, 6, 7};
    rs2_r = zrtp::Mac{0x80, 1, 2, 3, 4, 5, 6, 7};

    zrtp::Bytes pv_i(128, 0);
    zrtp::Bytes pv_r(128, 0);
    for (std::size_t i = 0; i < pv_i.size(); ++i) {
        pv_i[i] = static_cast<std::uint8_t>(i + 1);
        pv_r[i] = static_cast<std::uint8_t>(i + 101);
    }

    auto dh2 = dh_packet(zrtp::MessageType::DhPart2, result.h1_i, pv_i, rs1_i,
                         rs2_i, result.h0_i, 11);
    auto dh1 = dh_packet(zrtp::MessageType::DhPart1, result.h1_r, pv_r, rs1_r,
                         rs2_r, result.h0_r, 10);
    if (!dh2 || !dh1) {
        result.error = dh2 ? dh1.error() : dh2.error();
        return result;
    }
    result.dh2 = dh2.value();
    result.dh1 = dh1.value();

    auto hello_r = seal(zrtp::MessageType::Hello, hello_r_payload,
                        zrtp::ByteView(result.h2_r), 3);
    if (!hello_r) {
        result.error = hello_r.error();
        return result;
    }
    result.hello_r = hello_r.value();

    auto calculated_hvi = zrtp::compute_hvi(
        zrtp::default_crypto(), zrtp::ByteView(result.dh2.message),
        zrtp::ByteView(result.hello_r.message));
    if (!calculated_hvi) {
        result.error = calculated_hvi.error();
        return result;
    }
    zrtp::Digest hvi = calculated_hvi.value();
    if (corrupt_hvi) {
        hvi[0] ^= 0xFFu;
    }

    auto commit = commit_packet(result.zid_i, result.h2_i, hvi,
                                zrtp::ByteView(result.h1_i), 5);
    if (!commit) {
        result.error = commit.error();
        return result;
    }
    result.commit = commit.value();

    auto hello_i = hello_packet(result.zid_i, result.h3_i,
                                zrtp::ByteView(result.h2_i), 1);
    if (!hello_i) {
        result.error = hello_i.error();
        return result;
    }
    result.hello_i = hello_i.value();

    auto confirm1 = confirm_packet(zrtp::MessageType::Confirm1, result.h0_r,
                                   zrtp::ByteView(result.h0_r), 12);
    auto confirm2 = confirm_packet(zrtp::MessageType::Confirm2, result.h0_i,
                                   zrtp::ByteView(result.h0_i), 13);
    if (!confirm1 || !confirm2) {
        result.error = confirm1 ? confirm2.error() : confirm1.error();
        return result;
    }
    result.confirm1 = confirm1.value();
    result.confirm2 = confirm2.value();
    result.ok = true;
    return result;
}

zrtp::VerifierConfig default_config() {
    zrtp::VerifierConfig config;
    config.crypto = zrtp::default_crypto();
    config.dh_result = zrtp::Bytes{0x01, 0x23, 0x45, 0x67, 0x89, 0xAB,
                                   0xCD, 0xEF, 0x10, 0x32, 0x54, 0x76,
                                   0x98, 0xBA, 0xDC, 0xFE};
    return config;
}

zrtp::Status feed_until(zrtp::HandshakeVerifier& verifier,
                        const BuiltHandshake& built, int count) {
    zrtp::Status status = zrtp::Status::success();
    const zrtp::Speaker speakers[] = {
        zrtp::Speaker::Initiator, zrtp::Speaker::Responder,
        zrtp::Speaker::Initiator, zrtp::Speaker::Responder,
        zrtp::Speaker::Initiator, zrtp::Speaker::Responder,
        zrtp::Speaker::Initiator};
    const zrtp::Packet* packets[] = {
        &built.hello_i, &built.hello_r, &built.commit, &built.dh1,
        &built.dh2,    &built.confirm1, &built.confirm2};
    for (int i = 0; i < count; ++i) {
        status = verifier.ingest(speakers[i], *packets[i]);
        if (!status) {
            std::cerr << "feed step " << i << " failed: "
                      << static_cast<int>(status.code()) << " "
                      << status.error().message << "\n";
            return status;
        }
    }
    return status;
}

void test_crypto_vectors() {
    const zrtp::Digest sha_abc = zrtp::sha256(zrtp::ByteView("abc"));
    CHECK(zrtp::bytes_to_hex(sha_abc) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const zrtp::Bytes key = {
        0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b,
        0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b};
    const zrtp::Digest hmac = zrtp::hmac_sha256(zrtp::ByteView(key),
                                                zrtp::ByteView("Hi There"));
    CHECK(zrtp::bytes_to_hex(hmac) ==
          "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    CHECK(zrtp::crc32c(zrtp::ByteView("123456789")) == 0xE3069283u);

    const zrtp::Bytes aes128_key = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
        0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};
    const zrtp::Bytes aes128_block = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    auto aes128 = zrtp::aes_encrypt_block(zrtp::ByteView(aes128_key),
                                          zrtp::ByteView(aes128_block));
    CHECK_OK(aes128);
    const zrtp::Bytes expected_aes128 = {
        0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
        0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a};
    CHECK(aes128 &&
          std::equal(expected_aes128.begin(), expected_aes128.end(),
                     aes128.value().begin()));

    zrtp::Bytes aes256_key(32, 0);
    for (std::size_t i = 0; i < aes256_key.size(); ++i) {
        aes256_key[i] = static_cast<std::uint8_t>(i);
    }
    auto aes256 = zrtp::aes_encrypt_block(zrtp::ByteView(aes256_key),
                                          zrtp::ByteView(aes128_block));
    CHECK_OK(aes256);
    const zrtp::Bytes expected_aes256 = {
        0x8e, 0xa2, 0xb7, 0xca, 0x51, 0x67, 0x45, 0xbf,
        0xea, 0xfc, 0x49, 0x90, 0x4b, 0x49, 0x60, 0x89};
    CHECK(aes256 &&
          std::equal(expected_aes256.begin(), expected_aes256.end(),
                     aes256.value().begin()));

    zrtp::Digest sas{};
    sas[0] = sas[1] = sas[2] = sas[3] = 0xFF;
    CHECK(zrtp::encode_sas_zbase32(sas) == "9999");
    CHECK(zrtp::encode_sas_rfc4648(sas) == "7777");

    const zrtp::Bytes kdf_key(32, 0x42);
    const zrtp::Bytes kdf_context(32, 0x37);
    auto kdf = zrtp::zrtp_kdf(zrtp::default_crypto(), zrtp::ByteView(kdf_key),
                              "SAS", zrtp::ByteView(kdf_context), 256);
    CHECK_OK(kdf);
    if (kdf) {
        zrtp::Bytes expected_input;
        zrtp::append_be32(expected_input, 1);
        zrtp::append_bytes(expected_input, zrtp::ByteView("SAS"));
        expected_input.push_back(0);
        zrtp::append_bytes(expected_input, zrtp::ByteView(kdf_context));
        zrtp::append_be32(expected_input, 256);
        const zrtp::Digest expected_digest =
            zrtp::hmac_sha256(zrtp::ByteView(kdf_key),
                              zrtp::ByteView(expected_input));
        const zrtp::Bytes expected(expected_digest.begin(),
                                   expected_digest.end());
        CHECK(kdf.value() == expected);
    }
}

void test_packet_validation() {
    zrtp::HelloMessage hello;
    hello.version = "1.10";
    hello.client_id = "ZRTP-test-000001";
    hello.zid = zid_from(1);
    hello.h3 = digest_from(2);
    hello.hash_algorithms = {"S256"};
    hello.cipher_algorithms = {"AES1"};
    hello.auth_tag_algorithms = {"HS32"};
    hello.key_agreement_algorithms = {"DH3k"};
    hello.sas_algorithms = {"B32 "};
    const zrtp::Bytes payload = zrtp::build_hello_payload(hello);
    auto built = zrtp::build_packet(1, 0x11223344u, zrtp::MessageType::Hello,
                                    payload);
    CHECK_OK(built);
    auto parsed = zrtp::parse_packet(built.value());
    CHECK_OK(parsed);
    CHECK(parsed.value().type == zrtp::MessageType::Hello);
    CHECK(parsed.value().sequence == 1);
    CHECK(parsed.value().ssrc == 0x11223344u);

    zrtp::Bytes tampered = built.value();
    tampered[40] ^= 0x01u;
    auto bad_crc = zrtp::parse_packet(tampered);
    CHECK_ERR(bad_crc, zrtp::ErrorCode::CrcMismatch);

    zrtp::Bytes bad_prefix = built.value();
    bad_prefix[0] = 0x20;
    auto repaired = zrtp::repair_crc(bad_prefix);
    CHECK_OK(repaired);
    auto bad_prefix_parsed = zrtp::parse_packet(repaired.value());
    CHECK_ERR(bad_prefix_parsed, zrtp::ErrorCode::BadZrtpPrefix);

    zrtp::Bytes short_packet = built.value();
    short_packet.resize(short_packet.size() - 4);
    auto short_result = zrtp::parse_packet(short_packet);
    CHECK_ERR(short_result, zrtp::ErrorCode::LengthMismatch);

    auto bad_len = zrtp::build_packet(1, 1, zrtp::MessageType::Hello,
                                     zrtp::Bytes(2, 0));
    CHECK_ERR(bad_len, zrtp::ErrorCode::Misaligned);
}

void test_hello_suite_overflow() {
    zrtp::Bytes payload;
    payload.insert(payload.end(), {'1', '.', '1', '0'});
    payload.insert(payload.end(), 16, 'A');
    payload.insert(payload.end(), 32, 0);
    payload.insert(payload.end(), 12, 0);
    // hash_count=7, cipher=7, auth=7, key=7, sas=7 => 35 words requested,
    // but only two MAC words are present.
    zrtp::append_be32(payload, 0x00077777u);
    payload.insert(payload.end(), 8, 0);
    auto built = zrtp::build_packet(1, 1, zrtp::MessageType::Hello, payload);
    CHECK_OK(built);
    auto parsed = zrtp::parse_packet(built.value());
    CHECK_OK(parsed);
    auto hello = zrtp::parse_hello(parsed.value(), zrtp::default_crypto());
    CHECK_ERR(hello, zrtp::ErrorCode::SuiteListOverflow);
}

void test_complete_handshake_and_sas() {
    const BuiltHandshake built = build_handshake(false, false);
    CHECK(built.ok);
    if (!built.ok) {
        std::cerr << built.error.message << "\n";
        return;
    }
    zrtp::HandshakeVerifier verifier(default_config());
    CHECK_OK(feed_until(verifier, built, 4));
    auto early = verifier.derive_keys();
    CHECK_ERR(early, zrtp::ErrorCode::NotComplete);
    CHECK_OK(verifier.ingest(zrtp::Speaker::Initiator, built.dh2));
    CHECK_OK(verifier.ingest(zrtp::Speaker::Responder, built.confirm1));
    CHECK_OK(verifier.ingest(zrtp::Speaker::Initiator, built.confirm2));
    CHECK(verifier.state() == zrtp::HandshakeState::Complete);

    auto keys = verifier.derive_keys();
    CHECK_OK(keys);
    if (!keys) return;
    CHECK(keys.value().zrtp_key_initiator.size() == 32);
    CHECK(keys.value().zrtp_key_responder.size() == 32);
    CHECK(keys.value().mac_key_initiator.size() == 32);
    CHECK(keys.value().mac_key_responder.size() == 32);
    CHECK(keys.value().sas.size() == 4);
    CHECK(keys.value().sas_word ==
          ((static_cast<std::uint32_t>(keys.value().sas_hash[0]) << 24) |
           (static_cast<std::uint32_t>(keys.value().sas_hash[1]) << 16) |
           (static_cast<std::uint32_t>(keys.value().sas_hash[2]) << 8) |
           static_cast<std::uint32_t>(keys.value().sas_hash[3])));
    CHECK(keys.value().sashash == keys.value().sas_word);
    CHECK(keys.value().zrtpkeyi() == keys.value().zrtp_key_initiator);
    CHECK(keys.value().mackeyr() == keys.value().mac_key_responder);
    CHECK(keys.value().zrtp_key_initiator != keys.value().zrtp_key_responder);
    CHECK(keys.value().mac_key_initiator != keys.value().mac_key_responder);

    auto handshake = verifier.verified_handshake();
    CHECK_OK(handshake);
    if (!handshake) return;
    CHECK(handshake.value().keys.sas == keys.value().sas);
    CHECK(!handshake.value().s0.empty());
    auto retained = verifier.new_retained_secret();
    CHECK_OK(retained);
    if (retained) {
        CHECK(retained.value().size() == 32);
    }
}

void test_hello_downgrade_caught_by_h2() {
    BuiltHandshake built = build_handshake(false, false);
    CHECK(built.ok);
    if (!built.ok) return;

    // The attacker rewrites the offered strong cipher after the Hello MAC was
    // calculated, then repairs the non-cryptographic CRC. H2 must catch it.
    const std::size_t cipher_offset_in_packet =
        zrtp::kZrtpHeaderSize + zrtp::kMessageHeaderSize + 4 + 16 + 32 + 12 + 4 +
        4;  // one S256 word precedes the cipher list
    zrtp::Bytes tampered = built.hello_i.raw;
    std::memcpy(tampered.data() + cipher_offset_in_packet, "AES1", 4);
    auto repaired = zrtp::repair_crc(tampered);
    CHECK_OK(repaired);
    auto parsed = zrtp::parse_packet(repaired.value());
    CHECK_OK(parsed);
    if (!parsed) return;

    zrtp::HandshakeVerifier verifier(default_config());
    CHECK_OK(verifier.ingest(zrtp::Speaker::Initiator, parsed.value()));
    CHECK_OK(verifier.ingest(zrtp::Speaker::Responder, built.hello_r));
    auto commit = verifier.ingest(zrtp::Speaker::Initiator, built.commit);
    CHECK_ERR(commit, zrtp::ErrorCode::MacMismatch);
    CHECK(verifier.state() == zrtp::HandshakeState::Failed);
}

void test_hvi_mismatch() {
    const BuiltHandshake built = build_handshake(true, false);
    CHECK(built.ok);
    if (!built.ok) return;
    zrtp::HandshakeVerifier verifier(default_config());
    CHECK_OK(feed_until(verifier, built, 4));
    auto dh2 = verifier.ingest(zrtp::Speaker::Initiator, built.dh2);
    CHECK_ERR(dh2, zrtp::ErrorCode::HviMismatch);
}

void test_out_of_order_transition() {
    const BuiltHandshake built = build_handshake(false, false);
    CHECK(built.ok);
    if (!built.ok) return;
    zrtp::HandshakeVerifier verifier(default_config());
    CHECK_OK(verifier.ingest(zrtp::Speaker::Initiator, built.hello_i));
    CHECK_OK(verifier.ingest(zrtp::Speaker::Responder, built.hello_r));
    auto premature = verifier.ingest(zrtp::Speaker::Initiator, built.dh2);
    CHECK_ERR(premature, zrtp::ErrorCode::InvalidTransition);
}

void test_dual_initiator_arbitration() {
    zrtp::CommitMessage first;
    zrtp::CommitMessage second;
    first.zid = zid_from(1);
    second.zid = zid_from(2);
    first.key_agreement_algorithm = "DH3k";
    second.key_agreement_algorithm = "DH3k";
    first.hvi = digest_from(0x10);
    second.hvi = digest_from(0x20);
    zrtp::HelloFlags flags;
    auto decision = zrtp::arbitrate_commit_conflict(first, flags, second, flags);
    CHECK_OK(decision);
    if (!decision) return;
    CHECK(decision.value().winner == zrtp::CommitTieResult::Winner::Second);

    second.hvi = first.hvi;
    auto tied = zrtp::arbitrate_commit_conflict(first, flags, second, flags);
    CHECK_OK(tied);
    if (!tied) return;
    CHECK(tied.value().winner == zrtp::CommitTieResult::Winner::Second);
    CHECK(tied.value().decided_by_zid);

    first.zid = second.zid;
    auto invalid = zrtp::arbitrate_commit_conflict(first, flags, second, flags);
    CHECK_ERR(invalid, zrtp::ErrorCode::SameZid);
}

void test_retained_secret_and_replay() {
    const zrtp::Bytes rs1(32, 0x5A);
    const BuiltHandshake built = build_handshake(false, false, rs1);
    CHECK(built.ok);
    if (!built.ok) return;

    zrtp::RetainedSecretCache cache;
    zrtp::RetainedSecretRecord record;
    record.peer_zid = built.zid_r;
    record.rs1 = rs1;
    record.rs2 = zrtp::Bytes(32, 0x6B);
    cache.put(record);

    zrtp::ReplayGuard replay;
    zrtp::VerifierConfig config = default_config();
    config.retained_secrets = &cache;
    config.replay_guard = &replay;
    zrtp::HandshakeVerifier verifier(config);
    CHECK_OK(feed_until(verifier, built, 7));
    auto session = verifier.verified_handshake();
    CHECK_OK(session);
    if (session) {
        CHECK(session.value().retained_secret_matched);
    }

    zrtp::HandshakeVerifier replayed(config);
    CHECK_OK(replayed.ingest(zrtp::Speaker::Initiator, built.hello_i));
    CHECK_OK(replayed.ingest(zrtp::Speaker::Responder, built.hello_r));
    auto replay_result =
        replayed.ingest(zrtp::Speaker::Initiator, built.commit);
    CHECK_ERR(replay_result, zrtp::ErrorCode::ReplayDetected);
}

void test_retained_secret_id_mismatch() {
    const zrtp::Bytes rs1(32, 0x5A);
    const BuiltHandshake built = build_handshake(false, true, rs1);
    CHECK(built.ok);
    if (!built.ok) return;
    zrtp::RetainedSecretCache cache;
    zrtp::RetainedSecretRecord record;
    record.peer_zid = built.zid_r;
    record.rs1 = rs1;
    cache.put(record);
    zrtp::VerifierConfig config = default_config();
    config.retained_secrets = &cache;
    config.require_retained_secret = true;
    zrtp::HandshakeVerifier verifier(config);
    CHECK_OK(feed_until(verifier, built, 4));
    auto dh2 = verifier.ingest(zrtp::Speaker::Initiator, built.dh2);
    CHECK_ERR(dh2, zrtp::ErrorCode::RetainedSecretMismatch);
}

void test_confirm_chain_tamper() {
    BuiltHandshake built = build_handshake(false, false);
    CHECK(built.ok);
    if (!built.ok) return;
    zrtp::HandshakeVerifier verifier(default_config());
    CHECK_OK(feed_until(verifier, built, 5));
    zrtp::Bytes tampered = built.confirm1.raw;
    tampered[zrtp::kZrtpHeaderSize + zrtp::kMessageHeaderSize + 5] ^= 0x01u;
    auto repaired = zrtp::repair_crc(tampered);
    CHECK_OK(repaired);
    auto parsed = zrtp::parse_packet(repaired.value());
    CHECK_OK(parsed);
    if (!parsed) return;
    auto result = verifier.ingest(zrtp::Speaker::Responder, parsed.value());
    CHECK_ERR(result, zrtp::ErrorCode::HashChainMismatch);
}

void test_reserved_hello_flags() {
    const BuiltHandshake built = build_handshake(false, false);
    CHECK(built.ok);
    if (!built.ok) return;
    zrtp::Bytes tampered = built.hello_i.raw;
    const std::size_t flags_offset =
        zrtp::kZrtpHeaderSize + zrtp::kMessageHeaderSize + 64;
    tampered[flags_offset] |= 0x80u;  // reserved bit 31
    auto repaired = zrtp::repair_crc(tampered);
    CHECK_OK(repaired);
    auto parsed = zrtp::parse_packet(repaired.value());
    CHECK_OK(parsed);
    if (!parsed) return;
    auto hello = zrtp::parse_hello(parsed.value(), zrtp::default_crypto());
    CHECK_ERR(hello, zrtp::ErrorCode::ReservedBitsSet);
}

void test_rfc_encrypted_confirm() {
    const BuiltHandshake built = build_handshake(false, false);
    CHECK(built.ok);
    if (!built.ok) return;
    auto total = zrtp::compute_total_hash(
        zrtp::default_crypto(), zrtp::ByteView(built.hello_r.message),
        zrtp::ByteView(built.commit.message),
        zrtp::ByteView(built.dh1.message),
        zrtp::ByteView(built.dh2.message));
    CHECK_OK(total);
    if (!total) return;
    zrtp::VerifierConfig config = default_config();
    auto s0 = zrtp::compute_s0(
        zrtp::default_crypto(), zrtp::ByteView(config.dh_result), built.zid_i,
        built.zid_r, total.value());
    CHECK_OK(s0);
    if (!s0) return;
    zrtp::KdfContext context;
    context.initiator_zid = built.zid_i;
    context.responder_zid = built.zid_r;
    context.total_hash = total.value();
    zrtp::DerivationOptions options;
    options.zrtp_key_bits = 256;  // Commit selected AES3.
    auto keys = zrtp::derive_session_keys(
        zrtp::default_crypto(),
        zrtp::Bytes(s0.value().begin(), s0.value().end()), context, options);
    CHECK_OK(keys);
    if (!keys) return;

    std::array<std::uint8_t, 16> iv_r{};
    std::array<std::uint8_t, 16> iv_i{};
    for (std::size_t i = 0; i < iv_r.size(); ++i) {
        iv_r[i] = static_cast<std::uint8_t>(0x90 + i);
        iv_i[i] = static_cast<std::uint8_t>(0xA0 + i);
    }
    auto confirm1 = rfc_confirm_packet(
        zrtp::MessageType::Confirm1, built.h0_r,
        zrtp::ByteView(keys.value().zrtp_key_responder),
        zrtp::ByteView(keys.value().mac_key_responder), iv_r, 12);
    auto confirm2 = rfc_confirm_packet(
        zrtp::MessageType::Confirm2, built.h0_i,
        zrtp::ByteView(keys.value().zrtp_key_initiator),
        zrtp::ByteView(keys.value().mac_key_initiator), iv_i, 13);
    CHECK_OK(confirm1);
    CHECK_OK(confirm2);
    if (!confirm1 || !confirm2) return;

    zrtp::HandshakeVerifier verifier(config);
    CHECK_OK(feed_until(verifier, built, 5));
    CHECK_OK(verifier.ingest(zrtp::Speaker::Responder, confirm1.value()));
    CHECK_OK(verifier.ingest(zrtp::Speaker::Initiator, confirm2.value()));
    CHECK(verifier.state() == zrtp::HandshakeState::Complete);
    auto derived = verifier.derive_keys();
    CHECK_OK(derived);
    if (derived) {
        CHECK(derived.value().sas == keys.value().sas);
    }

    zrtp::HandshakeVerifier external_plaintext(config);
    CHECK_OK(feed_until(external_plaintext, built, 5));
    CHECK_OK(external_plaintext.ingest_confirm(
        zrtp::Speaker::Responder, confirm1.value(), built.h0_r, 0x02, 3600));
    CHECK_OK(external_plaintext.ingest_confirm(
        zrtp::Speaker::Initiator, confirm2.value(), built.h0_i, 0x02, 3600));
    CHECK(external_plaintext.state() == zrtp::HandshakeState::Complete);
}

}  // namespace

int main() {
    test_crypto_vectors();
    test_packet_validation();
    test_hello_suite_overflow();
    test_complete_handshake_and_sas();
    test_hello_downgrade_caught_by_h2();
    test_hvi_mismatch();
    test_out_of_order_transition();
    test_dual_initiator_arbitration();
    test_retained_secret_and_replay();
    test_retained_secret_id_mismatch();
    test_confirm_chain_tamper();
    test_reserved_hello_flags();
    test_rfc_encrypted_confirm();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "all zrtp verifier tests passed\n";
    return 0;
}
