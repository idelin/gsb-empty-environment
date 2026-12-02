#include "mikey/crypto.hpp"
#include "mikey/mikey.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using mikey::Bytes;
using mikey::ByteView;

constexpr std::uint32_t kCsbId = 0x11223344U;
constexpr std::uint32_t kSsrc = 0x55667788U;
constexpr std::uint64_t kNowUnix = 1700000000ULL;
constexpr std::uint64_t kNtpEpochOffset = 2208988800ULL;
constexpr std::uint64_t kNtpValue =
    ((kNowUnix + kNtpEpochOffset) << 32U) | 0x12345678ULL;

int g_failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        std::cerr << file << ':' << line << ": check failed: " << expression
                  << '\n';
        ++g_failures;
    }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)

void check_error(const mikey::Status& status, mikey::ErrorCode expected,
                 const char* expression, const char* file, int line) {
    if (status.ok() || status.code != expected) {
        std::cerr << file << ':' << line << ": " << expression
                  << " expected " << mikey::error_code_name(expected)
                  << " but got " << mikey::error_code_name(status.code)
                  << " (" << status.detail << ")\n";
        ++g_failures;
    }
}

#define CHECK_ERROR(result, expected) \
    check_error((result).status, (expected), #result, __FILE__, __LINE__)

Bytes from_hex(const std::string& hex) {
    Bytes out;
    if ((hex.size() % 2) != 0) {
        throw std::runtime_error("odd hex string");
    }
    const auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
            return c - 'a' + 10;
        }
        if (c >= 'A' && c <= 'F') {
            return c - 'A' + 10;
        }
        throw std::runtime_error("invalid hex digit");
    };
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        out.push_back(static_cast<std::uint8_t>(
            (nibble(hex[i]) << 4) | nibble(hex[i + 1])));
    }
    return out;
}

std::string to_hex(ByteView data) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (std::uint8_t byte : data) {
        out.push_back(digits[byte >> 4U]);
        out.push_back(digits[byte & 0x0fU]);
    }
    return out;
}

void check_bytes(ByteView actual, ByteView expected, const char* expression,
                 const char* file, int line) {
    if (actual.size() != expected.size() ||
        !std::equal(actual.begin(), actual.end(), expected.begin())) {
        std::cerr << file << ':' << line << ": " << expression
                  << " expected " << to_hex(expected) << " but got "
                  << to_hex(actual) << '\n';
        ++g_failures;
    }
}

#define CHECK_BYTES(actual, expected) \
    check_bytes((actual), (expected), #actual, __FILE__, __LINE__)

void put16(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8U));
    out.push_back(static_cast<std::uint8_t>(value));
}

void put32(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 24U));
    out.push_back(static_cast<std::uint8_t>(value >> 16U));
    out.push_back(static_cast<std::uint8_t>(value >> 8U));
    out.push_back(static_cast<std::uint8_t>(value));
}

void put64(Bytes& out, std::uint64_t value) {
    put32(out, static_cast<std::uint32_t>(value >> 32U));
    put32(out, static_cast<std::uint32_t>(value));
}

void append(Bytes& out, ByteView value) {
    out.insert(out.end(), value.begin(), value.end());
}

Bytes payload(std::uint8_t next, std::uint8_t type, ByteView body) {
    const std::size_t total = 4 + body.size();
    if (total > 0xffffU) {
        throw std::runtime_error("test payload is too large");
    }
    Bytes out;
    out.push_back(next);
    out.push_back(type);
    put16(out, static_cast<std::uint16_t>(total));
    append(out, body);
    return out;
}

Bytes common_header(std::uint8_t data_type, std::uint8_t next,
                    std::uint32_t csb_id, bool verification_requested) {
    Bytes out;
    out.push_back(1);
    out.push_back(data_type);
    out.push_back(next);
    out.push_back(static_cast<std::uint8_t>(
        1U | (verification_requested ? 0x80U : 0U)));
    put32(out, csb_id);
    out.push_back(1);
    out.push_back(0);
    put32(out, kSsrc);
    return out;
}

Bytes timestamp_payload(std::uint8_t next,
                        const mikey::TimestampPayload& timestamp) {
    Bytes body;
    body.push_back(static_cast<std::uint8_t>(timestamp.type));
    if (timestamp.type == mikey::TimestampType::Counter) {
        put32(body, static_cast<std::uint32_t>(timestamp.value));
    } else {
        put64(body, timestamp.value);
    }
    return payload(next, 5, body);
}

Bytes id_payload(std::uint8_t next, ByteView identity) {
    if (identity.size() > 255) {
        throw std::runtime_error("identity is too large");
    }
    Bytes body;
    body.push_back(0);
    body.push_back(static_cast<std::uint8_t>(identity.size()));
    append(body, identity);
    return payload(next, 6, body);
}

Bytes sp_payload(std::uint8_t next, std::uint8_t encr_algorithm,
                 std::uint8_t auth_algorithm) {
    Bytes params;
    params.push_back(0);
    params.push_back(1);
    params.push_back(encr_algorithm);
    params.push_back(2);
    params.push_back(1);
    params.push_back(auth_algorithm);

    Bytes body;
    body.push_back(1);
    body.push_back(0);
    put16(body, static_cast<std::uint16_t>(params.size()));
    append(body, params);
    return payload(next, 10, body);
}

Bytes key_data_payload(ByteView key, std::uint8_t kv,
                       std::uint32_t spi, std::uint32_t valid_from,
                       std::uint32_t valid_until) {
    Bytes body;
    if (kv == 1) {
        put32(body, spi);
    } else if (kv == 2) {
        put32(body, valid_from);
        put32(body, valid_until);
    }
    append(body, key);

    Bytes out;
    out.push_back(static_cast<std::uint8_t>(0x20U | kv));
    put16(out, static_cast<std::uint16_t>(body.size()));
    append(out, body);
    return out;
}

Bytes aes_iv(ByteView salt_key, mikey::DerivationMode mode,
             std::uint32_t csb_id,
             const mikey::TimestampPayload& timestamp) {
    Bytes iv(16, 0);
    if (mode != mikey::DerivationMode::NamedLabels) {
        std::array<std::uint8_t, 14> mask{};
        mask[2] = static_cast<std::uint8_t>(csb_id >> 24U);
        mask[3] = static_cast<std::uint8_t>(csb_id >> 16U);
        mask[4] = static_cast<std::uint8_t>(csb_id >> 8U);
        mask[5] = static_cast<std::uint8_t>(csb_id);
        if (timestamp.type == mikey::TimestampType::Counter) {
            mask[10] = static_cast<std::uint8_t>(timestamp.value >> 24U);
            mask[11] = static_cast<std::uint8_t>(timestamp.value >> 16U);
            mask[12] = static_cast<std::uint8_t>(timestamp.value >> 8U);
            mask[13] = static_cast<std::uint8_t>(timestamp.value);
        } else {
            for (std::size_t i = 0; i < 8; ++i) {
                mask[6 + i] = static_cast<std::uint8_t>(
                    timestamp.value >> (56U - static_cast<unsigned>(i) * 8U));
            }
        }
        for (std::size_t i = 0; i < 14; ++i) {
            iv[i] = static_cast<std::uint8_t>(salt_key[i] ^ mask[i]);
        }
    } else {
        std::copy_n(salt_key.data(),
                    std::min<std::size_t>(14, salt_key.size()), iv.data());
    }
    return iv;
}

struct InitiatorOptions {
    std::uint32_t csb_id = kCsbId;
    mikey::TimestampPayload timestamp{
        mikey::TimestampType::NtpUtc, kNtpValue, 0};
    std::uint8_t encr_alg = 1;
    std::uint8_t mac_alg = 2;
    std::uint8_t sp_encr_alg = 1;
    std::uint8_t sp_auth_alg = 2;
    bool verification_requested = true;
    std::string initiator = "alice";
    std::string responder = "bob";
    Bytes tek = from_hex("00112233445566778899aabbccddeeff");
    std::uint8_t kv = 0;
    std::uint32_t spi = 0x01020304U;
    std::uint32_t valid_from = 0;
    std::uint32_t valid_until = 0;
};

Bytes build_initiator(ByteView psk, const InitiatorOptions& options,
                      mikey::DerivationMode mode =
                          mikey::DerivationMode::Rfc3830Constants) {
    const Bytes rand(16, 0x5a);
    const mikey::CryptoCallbacks crypto;
    auto keys = mikey::derive_kemac_keys(
        psk, options.csb_id, rand, mikey::KeyLengths{}, mode, crypto);
    if (!keys) {
        throw std::runtime_error("failed to derive test KEMAC keys");
    }

    const Bytes plaintext =
        key_data_payload(options.tek, options.kv, options.spi,
                         options.valid_from, options.valid_until);
    Bytes encrypted;
    if (options.encr_alg == 1) {
        encrypted = mikey::crypto::aes_128_ctr(
            keys->encr_key,
            aes_iv(keys->salt_key, keys->mode, options.csb_id,
                   options.timestamp),
            plaintext);
    } else {
        encrypted = plaintext;
    }

    const std::size_t mac_length = options.mac_alg == 2 ? 32 : 0;
    Bytes kemac_body;
    kemac_body.push_back(options.encr_alg);
    put16(kemac_body, static_cast<std::uint16_t>(encrypted.size()));
    append(kemac_body, encrypted);
    kemac_body.push_back(options.mac_alg);
    put16(kemac_body, static_cast<std::uint16_t>(mac_length));
    kemac_body.insert(kemac_body.end(), mac_length, 0);

    Bytes wire = common_header(0, 5, options.csb_id,
                               options.verification_requested);
    append(wire, timestamp_payload(11, options.timestamp));
    const Bytes rand_payload = payload(6, 11, rand);
    append(wire, rand_payload);
    append(wire, id_payload(6, options.initiator));
    append(wire, id_payload(10, options.responder));
    append(wire, sp_payload(1, options.sp_encr_alg, options.sp_auth_alg));
    append(wire, payload(0, 1, kemac_body));

    if (mac_length != 0) {
        const std::size_t mac_offset = wire.size() - mac_length;
        const Bytes tag = mikey::crypto::hmac_sha256(
            keys->auth_key, ByteView(wire.data(), mac_offset));
        std::copy(tag.begin(), tag.end(), wire.begin() +
                                           static_cast<std::ptrdiff_t>(mac_offset));
    }
    return wire;
}

Bytes build_verification(const InitiatorOptions& options,
                         const mikey::DerivedKeys& keys,
                         ByteView initiator = ByteView("alice"),
                         ByteView responder = ByteView("bob")) {
    Bytes wire = common_header(1, 5, options.csb_id, false);
    append(wire, timestamp_payload(6, options.timestamp));
    append(wire, id_payload(6, responder));
    append(wire, id_payload(9, initiator));

    Bytes ver_body;
    ver_body.push_back(2);
    ver_body.insert(ver_body.end(), 32, 0);
    append(wire, payload(0, 9, ver_body));

    const std::size_t mac_offset = wire.size() - 32;
    const Bytes input = mikey::verification_mac_input(
        ByteView(wire.data(), mac_offset), initiator, responder,
        options.timestamp);
    const Bytes tag = mikey::crypto::hmac_sha256(keys.auth_key, input);
    std::copy(tag.begin(), tag.end(), wire.begin() +
                                           static_cast<std::ptrdiff_t>(mac_offset));
    return wire;
}

mikey::VerifierConfig test_config(ByteView psk) {
    mikey::VerifierConfig config;
    config.psk = psk.to_bytes();
    config.unix_time_seconds = [] { return kNowUnix; };
    return config;
}

void test_crypto_vectors() {
    CHECK_BYTES(mikey::crypto::sha256(ByteView("abc")),
                from_hex("ba7816bf8f01cfea414140de5dae2223"
                         "b00361a396177a9cb410ff61f20015ad"));

    const Bytes hmac_key(20, 0x0b);
    CHECK_BYTES(
        mikey::crypto::hmac_sha256(hmac_key, ByteView("Hi There")),
        from_hex("b0344c61d8db38535ca8afceaf0bf12b"
                 "881dc200c9833da726e9376c2e32cff7"));

    const Bytes aes_key =
        from_hex("000102030405060708090a0b0c0d0e0f");
    const Bytes aes_pt =
        from_hex("00112233445566778899aabbccddeeff");
    const Bytes aes_iv =
        from_hex("00000000000000000000000000000000");
    CHECK_BYTES(
        mikey::crypto::aes_128_ctr(aes_key, aes_iv, aes_pt),
        from_hex("c6b01904c3da3df5e7d62bd96d153686"));
}

void test_valid_two_way_exchange() {
    const Bytes psk = from_hex(
        "000102030405060708090a0b0c0d0e0f"
        "101112131415161718191a1b1c1d1e1f");
    auto verifier = mikey::SessionVerifier::create(test_config(psk));
    CHECK(verifier.ok());
    if (!verifier) {
        return;
    }

    InitiatorOptions options;
    const Bytes initiator_message = build_initiator(psk, options);
    auto accepted = verifier->accept_initiator(initiator_message);
    CHECK(accepted.ok());
    if (!accepted) {
        std::cerr << "initiator rejection: "
                  << mikey::error_code_name(accepted.status.code) << " "
                  << accepted.status.detail << '\n';
        return;
    }
    CHECK(accepted->message.header.csb_id == kCsbId);
    CHECK(accepted->message.header.verification_requested);
    CHECK(accepted->message.timestamp->type ==
          mikey::TimestampType::NtpUtc);
    CHECK(accepted->message.rand->value.size() == 16);
    CHECK(accepted->key_data.size() == 1);
    CHECK_BYTES(accepted->key_data.front().key, options.tek);
    CHECK(accepted->transport_keys.auth_key.size() == 32);
    CHECK(accepted->transport_keys.salt_key.size() == 14);

    const Bytes verification_message =
        build_verification(options, accepted->transport_keys);
    auto verified = verifier->accept_verification(verification_message);
    CHECK(verified.ok());
    if (!verified) {
        std::cerr << "verification rejection: "
                  << mikey::error_code_name(verified.status.code) << " "
                  << verified.status.detail << '\n';
        return;
    }
    CHECK(verified->csb_id == kCsbId);
    CHECK(verified->initiator_timestamp.value == options.timestamp.value);

    auto replayed_v = verifier->accept_verification(verification_message);
    CHECK_ERROR(replayed_v, mikey::ErrorCode::NoVerificationState);
}

void test_null_algorithm_downgrade() {
    const Bytes psk = from_hex("aabbccddeeff00112233445566778899");
    auto verifier = mikey::SessionVerifier::create(test_config(psk));
    CHECK(verifier.ok());
    if (!verifier) {
        return;
    }

    InitiatorOptions null_encr;
    null_encr.encr_alg = 0;
    null_encr.sp_encr_alg = 0;
    const Bytes null_encr_wire = build_initiator(psk, null_encr);
    auto parsed_null_encr = mikey::parse_message(null_encr_wire);
    CHECK_ERROR(parsed_null_encr, mikey::ErrorCode::NullEncryption);
    auto encr_result = verifier->accept_initiator(null_encr_wire);
    CHECK_ERROR(encr_result, mikey::ErrorCode::NullEncryption);

    InitiatorOptions null_mac;
    null_mac.mac_alg = 0;
    const Bytes null_mac_wire = build_initiator(psk, null_mac);
    auto parsed_null_mac = mikey::parse_message(null_mac_wire);
    CHECK_ERROR(parsed_null_mac, mikey::ErrorCode::NullMac);
    auto mac_result = verifier->accept_initiator(null_mac_wire);
    CHECK_ERROR(mac_result, mikey::ErrorCode::NullMac);
}

void test_next_payload_bounds() {
    const Bytes psk = from_hex("0102030405060708090a0b0c0d0e0f10");
    auto verifier = mikey::SessionVerifier::create(test_config(psk));
    CHECK(verifier.ok());
    if (!verifier) {
        return;
    }
    const InitiatorOptions options;
    const Bytes valid = build_initiator(psk, options);

    for (std::size_t length = 0; length < valid.size(); ++length) {
        auto prefix =
            mikey::parse_message(ByteView(valid.data(), length));
        CHECK(!prefix.ok());
    }

    Bytes truncated = valid;
    truncated.pop_back();
    auto trunc_result = verifier->accept_initiator(truncated);
    CHECK_ERROR(trunc_result, mikey::ErrorCode::PayloadChainTruncated);

    Bytes bad_next = valid;
    bad_next[2] = 11;
    auto next_result = verifier->accept_initiator(bad_next);
    CHECK_ERROR(next_result, mikey::ErrorCode::PayloadChainMismatch);

    auto parsed = mikey::parse_message(valid);
    CHECK(parsed.ok());
    if (parsed) {
        Bytes kemac_not_last = valid;
        kemac_not_last[parsed->kemac->offset] = 11;
        auto order_result = verifier->accept_initiator(kemac_not_last);
        CHECK_ERROR(order_result, mikey::ErrorCode::PayloadOrder);
    }
}

void test_replay_and_clock_window() {
    const Bytes psk = from_hex("1112131415161718191a1b1c1d1e1f20");
    auto verifier = mikey::SessionVerifier::create(test_config(psk));
    CHECK(verifier.ok());
    if (!verifier) {
        return;
    }

    InitiatorOptions first;
    const Bytes first_wire = build_initiator(psk, first);
    auto accepted = verifier->accept_initiator(first_wire);
    CHECK(accepted.ok());

    auto replay = verifier->accept_initiator(first_wire);
    CHECK_ERROR(replay, mikey::ErrorCode::ReplayDetected);

    InitiatorOptions newer = first;
    newer.timestamp.value += (1ULL << 32U);
    auto newer_result = verifier->accept_initiator(build_initiator(psk, newer));
    CHECK(newer_result.ok());

    InitiatorOptions other_csb = first;
    other_csb.csb_id = 0x99887766U;
    auto other_csb_result =
        verifier->accept_initiator(build_initiator(psk, other_csb));
    CHECK(other_csb_result.ok());

    InitiatorOptions other_initiator = first;
    other_initiator.initiator = "carol";
    other_initiator.responder = "dave";
    auto other_id_result =
        verifier->accept_initiator(build_initiator(psk, other_initiator));
    CHECK(other_id_result.ok());

    InitiatorOptions stale = first;
    stale.timestamp.value =
        ((kNowUnix + kNtpEpochOffset - 10000ULL) << 32U);
    auto stale_result =
        verifier->accept_initiator(build_initiator(psk, stale));
    CHECK_ERROR(stale_result, mikey::ErrorCode::TimestampOutOfWindow);
}

void test_mac_tamper_and_crypto_order() {
    const Bytes psk = from_hex("2122232425262728292a2b2c2d2e2f30");
    auto config = test_config(psk);
    bool aes_called = false;
    config.crypto.aes_ctr = [&aes_called](ByteView key, ByteView iv,
                                         ByteView input) {
        aes_called = true;
        return mikey::crypto::aes_128_ctr(key, iv, input);
    };
    auto verifier = mikey::SessionVerifier::create(std::move(config));
    CHECK(verifier.ok());
    if (!verifier) {
        return;
    }

    const InitiatorOptions options;
    Bytes tampered = build_initiator(psk, options);
    auto parsed = mikey::parse_message(tampered);
    CHECK(parsed.ok());
    if (!parsed) {
        return;
    }
    tampered[parsed->kemac->offset + 7] ^= 0x01U;
    auto mac_result = verifier->accept_initiator(tampered);
    CHECK_ERROR(mac_result, mikey::ErrorCode::MacVerificationFailed);
    CHECK(!aes_called);

    const Bytes valid_after_tamper = build_initiator(psk, options);
    auto recovered = verifier->accept_initiator(valid_after_tamper);
    CHECK(recovered.ok());

    Bytes sp_tampered = build_initiator(psk, options);
    auto sp_parsed = mikey::parse_message(sp_tampered);
    CHECK(sp_parsed.ok());
    if (sp_parsed) {
        sp_tampered[sp_parsed->security_policies.front().offset + 10] ^= 0x01U;
        auto sp_result = verifier->accept_initiator(sp_tampered);
        CHECK_ERROR(sp_result, mikey::ErrorCode::MacVerificationFailed);
    }
}

void test_policy_binding() {
    const Bytes psk = from_hex("3132333435363738393a3b3c3d3e3f40");
    auto verifier = mikey::SessionVerifier::create(test_config(psk));
    CHECK(verifier.ok());
    if (!verifier) {
        return;
    }

    InitiatorOptions mismatch;
    mismatch.sp_encr_alg = 2;
    auto result =
        verifier->accept_initiator(build_initiator(psk, mismatch));
    CHECK_ERROR(result, mikey::ErrorCode::SecurityPolicyMismatch);

    InitiatorOptions null_policy;
    null_policy.sp_encr_alg = 0;
    auto null_result =
        verifier->accept_initiator(build_initiator(psk, null_policy));
    CHECK_ERROR(null_result,
                mikey::ErrorCode::NullSecurityPolicyAlgorithm);

    InitiatorOptions null_auth_policy;
    null_auth_policy.sp_auth_alg = 0;
    auto null_auth_result =
        verifier->accept_initiator(build_initiator(psk, null_auth_policy));
    CHECK_ERROR(null_auth_result,
                mikey::ErrorCode::NullSecurityPolicyAlgorithm);
}

void test_verification_binding() {
    const Bytes psk = from_hex("4142434445464748494a4b4c4d4e4f50");
    auto verifier = mikey::SessionVerifier::create(test_config(psk));
    CHECK(verifier.ok());
    if (!verifier) {
        return;
    }

    InitiatorOptions first;
    const Bytes first_wire = build_initiator(psk, first);
    auto accepted_first = verifier->accept_initiator(first_wire);
    CHECK(accepted_first.ok());
    if (!accepted_first) {
        return;
    }
    const Bytes first_v =
        build_verification(first, accepted_first->transport_keys);

    InitiatorOptions second = first;
    second.timestamp.value += (2ULL << 32U);
    const Bytes second_wire = build_initiator(psk, second);
    auto accepted_second = verifier->accept_initiator(second_wire);
    CHECK(accepted_second.ok());
    if (!accepted_second) {
        return;
    }

    auto grafted = verifier->accept_verification(first_v);
    CHECK_ERROR(grafted, mikey::ErrorCode::CrossSessionMismatch);

    const Bytes second_v =
        build_verification(second, accepted_second->transport_keys);

    Bytes bad_v = second_v;
    bad_v.back() ^= 0x80U;
    auto bad_v_result = verifier->accept_verification(bad_v);
    CHECK_ERROR(bad_v_result, mikey::ErrorCode::VerificationFailed);

    auto valid_second = verifier->accept_verification(second_v);
    CHECK(valid_second.ok());
}

void test_counter_mode() {
    const Bytes psk = from_hex("5152535455565758595a5b5c5d5e5f60");
    auto verifier = mikey::SessionVerifier::create(test_config(psk));
    CHECK(verifier.ok());
    if (!verifier) {
        return;
    }

    InitiatorOptions options;
    options.timestamp.type = mikey::TimestampType::Counter;
    options.timestamp.value = 100;
    const Bytes wire = build_initiator(psk, options);
    auto accepted = verifier->accept_initiator(wire);
    CHECK(accepted.ok());
    auto replay = verifier->accept_initiator(wire);
    CHECK_ERROR(replay, mikey::ErrorCode::ReplayDetected);

    options.timestamp.value = 101;
    auto next = verifier->accept_initiator(build_initiator(psk, options));
    CHECK(next.ok());
}

void test_key_validity() {
    const Bytes psk = from_hex("6162636465666768696a6b6c6d6e6f70");

    {
        auto verifier = mikey::SessionVerifier::create(test_config(psk));
        CHECK(verifier.ok());
        if (!verifier) {
            return;
        }
        InitiatorOptions valid;
        valid.kv = 2;
        valid.valid_from = static_cast<std::uint32_t>(kNowUnix - 10);
        valid.valid_until = static_cast<std::uint32_t>(kNowUnix + 10);
        auto accepted =
            verifier->accept_initiator(build_initiator(psk, valid));
        CHECK(accepted.ok());
        if (accepted) {
            CHECK(accepted->key_data.front().kv == 2);
            CHECK(accepted->key_data.front().valid_from == valid.valid_from);
            CHECK(accepted->key_data.front().valid_until == valid.valid_until);
        }
    }

    {
        auto verifier = mikey::SessionVerifier::create(test_config(psk));
        CHECK(verifier.ok());
        if (!verifier) {
            return;
        }
        InitiatorOptions expired;
        expired.kv = 2;
        expired.valid_from = static_cast<std::uint32_t>(kNowUnix - 100);
        expired.valid_until = static_cast<std::uint32_t>(kNowUnix - 1);
        auto result =
            verifier->accept_initiator(build_initiator(psk, expired));
        CHECK_ERROR(result, mikey::ErrorCode::KeyExpired);

        InitiatorOptions inverted;
        inverted.kv = 2;
        inverted.valid_from = static_cast<std::uint32_t>(kNowUnix + 10);
        inverted.valid_until = static_cast<std::uint32_t>(kNowUnix - 10);
        auto inverted_result =
            verifier->accept_initiator(build_initiator(psk, inverted));
        CHECK_ERROR(inverted_result, mikey::ErrorCode::InvalidKeyValidity);
    }

    {
        auto verifier = mikey::SessionVerifier::create(test_config(psk));
        CHECK(verifier.ok());
        if (!verifier) {
            return;
        }
        InitiatorOptions spi;
        spi.kv = 1;
        spi.spi = 0x0a0b0c0dU;
        auto accepted = verifier->accept_initiator(build_initiator(psk, spi));
        CHECK(accepted.ok());
        if (accepted) {
            CHECK(accepted->key_data.front().spi == spi.spi);
        }
    }

    {
        auto verifier = mikey::SessionVerifier::create(test_config(psk));
        CHECK(verifier.ok());
        if (!verifier) {
            return;
        }
        InitiatorOptions short_key;
        short_key.tek.assign(8, 0x42);
        auto result =
            verifier->accept_initiator(build_initiator(psk, short_key));
        CHECK_ERROR(result, mikey::ErrorCode::InvalidKeyLength);
    }
}

void test_named_label_derivation() {
    const Bytes psk = from_hex("7172737475767778797a7b7c7d7e7f80");
    auto verifier = mikey::SessionVerifier::create(test_config(psk));
    CHECK(verifier.ok());
    if (!verifier) {
        return;
    }

    const InitiatorOptions options;
    const Bytes wire = build_initiator(
        psk, options, mikey::DerivationMode::NamedLabels);
    auto accepted = verifier->accept_initiator(wire);
    CHECK(accepted.ok());
    if (accepted) {
        CHECK(accepted->transport_keys.mode ==
              mikey::DerivationMode::NamedLabels);
        CHECK_BYTES(accepted->key_data.front().key, options.tek);
    }

    auto tgk_verifier = mikey::SessionVerifier::create(test_config(psk));
    CHECK(tgk_verifier.ok());
    if (!tgk_verifier) {
        return;
    }
    const Bytes tgk_wire = build_initiator(
        psk, options, mikey::DerivationMode::Rfc3830TgkConstants);
    auto tgk_accepted = tgk_verifier->accept_initiator(tgk_wire);
    CHECK(tgk_accepted.ok());
    if (tgk_accepted) {
        CHECK(tgk_accepted->transport_keys.mode ==
              mikey::DerivationMode::Rfc3830TgkConstants);
    }
}

}  // namespace

int main() {
    try {
        test_crypto_vectors();
        test_valid_two_way_exchange();
        test_null_algorithm_downgrade();
        test_next_payload_bounds();
        test_replay_and_clock_window();
        test_mac_tamper_and_crypto_order();
        test_policy_binding();
        test_verification_binding();
        test_counter_mode();
        test_key_validity();
        test_named_label_derivation();
    } catch (const std::exception& error) {
        std::cerr << "test aborted: " << error.what() << '\n';
        return 2;
    }

    if (g_failures != 0) {
        std::cerr << g_failures << " test failure(s)\n";
        return 1;
    }
    std::cout << "all MIKEY PSK verifier tests passed\n";
    return 0;
}
