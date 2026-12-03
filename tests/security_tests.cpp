#include "isis/security.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using isis::security::AuthTlvView;
using isis::security::Byte;
using isis::security::Bytes;
using isis::security::HashAlgorithm;
using isis::security::IsoLevel;
using isis::security::KeyChain;
using isis::security::KeyEntry;
using isis::security::LspId;
using isis::security::PduFamily;
using isis::security::PduLayout;
using isis::security::PduType;
using isis::security::SecurityError;
using isis::security::SystemId;
using isis::security::TimePoint;
using isis::security::TlvScan;
using isis::security::TlvView;
using isis::security::VerificationResult;
using isis::security::Verifier;
using isis::security::VerifyOptions;

struct TestFailure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

#define CHECK(expression)                                                     \
    do {                                                                      \
        if (!(expression)) {                                                  \
            throw TestFailure(std::string("check failed: ") + #expression +   \
                              " at " + __FILE__ + ":" +                       \
                              std::to_string(__LINE__));                      \
        }                                                                     \
    } while (false)

TimePoint at(std::int64_t seconds)
{
    return TimePoint(std::chrono::seconds(seconds));
}

TimePoint t0()
{
    return at(1000);
}

Bytes bytes_from_string(const std::string& value)
{
    return Bytes(value.begin(), value.end());
}

std::string to_hex(const Bytes& value)
{
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (Byte byte : value) {
        output << std::setw(2) << static_cast<unsigned>(byte);
    }
    return output.str();
}

SystemId make_system_id(Byte suffix)
{
    return SystemId{0x01, 0x02, 0x03, 0x04, 0x05, suffix};
}

void append_u16(Bytes& bytes, std::uint16_t value)
{
    bytes.push_back(static_cast<Byte>(value >> 8U));
    bytes.push_back(static_cast<Byte>(value));
}

void append_u32(Bytes& bytes, std::uint32_t value)
{
    bytes.push_back(static_cast<Byte>(value >> 24U));
    bytes.push_back(static_cast<Byte>(value >> 16U));
    bytes.push_back(static_cast<Byte>(value >> 8U));
    bytes.push_back(static_cast<Byte>(value));
}

void append_u64(Bytes& bytes, std::uint64_t value)
{
    bytes.push_back(static_cast<Byte>(value >> 56U));
    bytes.push_back(static_cast<Byte>(value >> 48U));
    bytes.push_back(static_cast<Byte>(value >> 40U));
    bytes.push_back(static_cast<Byte>(value >> 32U));
    bytes.push_back(static_cast<Byte>(value >> 24U));
    bytes.push_back(static_cast<Byte>(value >> 16U));
    bytes.push_back(static_cast<Byte>(value >> 8U));
    bytes.push_back(static_cast<Byte>(value));
}

void set_declared_length(Bytes& pdu)
{
    CHECK(pdu.size() >= 10);
    pdu[8] = static_cast<Byte>(pdu.size() >> 8U);
    pdu[9] = static_cast<Byte>(pdu.size());
}

Bytes make_tlv(Byte type, const Bytes& value)
{
    Bytes tlv;
    tlv.push_back(type);
    tlv.push_back(static_cast<Byte>(value.size()));
    tlv.insert(tlv.end(), value.begin(), value.end());
    return tlv;
}

Bytes make_lsp(SystemId origin,
               std::uint32_t sequence,
               std::uint16_t lifetime = 1200,
               const Bytes& body = {},
               PduType type = PduType::Level1Lsp,
               std::uint16_t checksum = 0x1234,
               Byte pseudonode = 0,
               Byte fragment = 0)
{
    Bytes pdu = {
        0x83,
        0,
        1,
        6,
        static_cast<Byte>(type),
        9,
        0,
        0,
    };
    append_u16(pdu, 0); // PDU length, filled below.
    append_u16(pdu, lifetime);
    pdu.insert(pdu.end(), origin.begin(), origin.end());
    pdu.push_back(pseudonode);
    pdu.push_back(fragment);
    append_u32(pdu, sequence);
    append_u16(pdu, checksum);
    pdu.push_back(0x03);
    pdu.insert(pdu.end(), body.begin(), body.end());
    set_declared_length(pdu);
    return pdu;
}

Bytes make_snp(bool csnp,
               SystemId origin,
               const Bytes& body,
               PduType type = PduType::Level1Csnp)
{
    Bytes pdu = {
        0x83,
        0,
        1,
        6,
        static_cast<Byte>(type),
        9,
        0,
        0,
    };
    append_u16(pdu, 0);
    pdu.insert(pdu.end(), origin.begin(), origin.end());
    if (csnp) {
        append_u32(pdu, 0);
        append_u32(pdu, 0);
    }
    pdu.insert(pdu.end(), body.begin(), body.end());
    set_declared_length(pdu);
    return pdu;
}

Bytes make_esn(std::uint64_t essn, std::uint32_t psn)
{
    Bytes value;
    append_u64(value, essn);
    append_u32(value, psn);
    return make_tlv(11, value);
}

KeyEntry make_key(std::uint16_t key_id,
                  HashAlgorithm algorithm,
                  const std::string& secret,
                  TimePoint valid_from = t0(),
                  TimePoint valid_until = TimePoint::max())
{
    KeyEntry key;
    key.key_id = key_id;
    key.algorithm = algorithm;
    key.key = bytes_from_string(secret);
    key.valid_from = valid_from;
    key.valid_until = valid_until;
    return key;
}

KeyChain make_chain(std::uint16_t key_id, HashAlgorithm algorithm,
                    const std::string& secret)
{
    return KeyChain({make_key(key_id, algorithm, secret)});
}

Bytes sign_ok(const Verifier& verifier, const Bytes& pdu,
              std::uint16_t key_id, TimePoint now = t0())
{
    const auto result = verifier.sign(pdu, key_id, now);
    CHECK(result.succeeded());
    return result.pdu;
}

const TlvView* find_tlv(const TlvScan& scan, Byte type)
{
    const TlvView* found = nullptr;
    for (const TlvView& tlv : scan.tlvs) {
        if (tlv.type == type) {
            CHECK(found == nullptr);
            found = &tlv;
        }
    }
    return found;
}

VerificationResult verify_ok(Verifier& verifier, const Bytes& pdu,
                             TimePoint now = t0(),
                             const std::string& scope = {})
{
    const auto result = verifier.verify(pdu, now, scope);
    CHECK(result.accepted);
    CHECK(result.error == SecurityError::None);
    return result;
}

void verify_error(Verifier& verifier, const Bytes& pdu,
                  SecurityError expected, TimePoint now = t0(),
                  const std::string& scope = {})
{
    const auto result = verifier.verify(pdu, now, scope);
    CHECK(!result.accepted);
    CHECK(result.error == expected);
}

void test_digest_vectors()
{
    const Bytes message = bytes_from_string("abc");
    CHECK(to_hex(isis::security::digest(HashAlgorithm::Sha1, message)) ==
          "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK(to_hex(isis::security::digest(HashAlgorithm::Sha224, message)) ==
          "23097d223405d8228642a477bda255b32aadbce4bda0b3f7e36c9da7");
    CHECK(to_hex(isis::security::digest(HashAlgorithm::Sha256, message)) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(to_hex(isis::security::digest(HashAlgorithm::Sha384, message)) ==
          "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed"
          "8086072ba1e7cc2358baeca134c825a7");
    CHECK(to_hex(isis::security::digest(HashAlgorithm::Sha512, message)) ==
          "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
          "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
}

void test_hmac_vectors()
{
    const Bytes key = bytes_from_string("Jefe");
    const Bytes message = bytes_from_string("what do ya want for nothing?");
    CHECK(to_hex(isis::security::hmac(HashAlgorithm::Sha1, key, message)) ==
          "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79");
    CHECK(to_hex(isis::security::hmac(HashAlgorithm::Sha224, key, message)) ==
          "a30e01098bc6dbbf45690f3a7e9e6d0f8bbea2a39e6148008fd05e44");
    CHECK(to_hex(isis::security::hmac(HashAlgorithm::Sha256, key, message)) ==
          "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    CHECK(to_hex(isis::security::hmac(HashAlgorithm::Sha384, key, message)) ==
          "af45d2e376484031617f78d2b58a6b1b9c7ef464f5a01b47e42ec3736322445e"
          "8e2240ca5e69e2c78b3239ecfab21649");
    CHECK(to_hex(isis::security::hmac(HashAlgorithm::Sha512, key, message)) ==
          "164b7a7bfcf819e2e395fbe73b56e0a387bd64222e831fd610270cd7ea250554"
          "9758bf75c05a994a6d034f65f8f0e6fdcaeab1a34d4a6b4b636e070a38bce737");

    const Bytes long_key(20, 0x0b);
    const Bytes hi_there = bytes_from_string("Hi There");
    CHECK(to_hex(isis::security::hmac(HashAlgorithm::Sha1, long_key, hi_there)) ==
          "b617318655057264e28bc0b6fb378c8ef146be00");
}

void test_auth_tlv_and_verification()
{
    Verifier verifier(make_chain(7, HashAlgorithm::Sha256, "topology-secret"));
    const Bytes body = make_tlv(128, {0xaa, 0xbb});
    const Bytes signed_pdu =
        sign_ok(verifier, make_lsp(make_system_id(0x01), 1, 1200, body), 7);

    const auto layout = isis::security::parse_pdu_layout(signed_pdu);
    CHECK(layout.has_value());
    const TlvScan scan = isis::security::scan_tlvs(signed_pdu, *layout);
    CHECK(scan.complete);
    const TlvView* auth_tlv = find_tlv(scan, 10);
    CHECK(auth_tlv != nullptr);
    CHECK(scan.tlvs.back().type == 10);
    CHECK(auth_tlv->length == 35);

    const auto auth = isis::security::parse_auth_tlv(signed_pdu, *auth_tlv);
    CHECK(auth.has_value());
    CHECK(auth->auth_type == 3);
    CHECK(auth->key_id == 7);
    CHECK(auth->digest_length == 32);
    CHECK(signed_pdu[8] == static_cast<Byte>(signed_pdu.size() >> 8U));
    CHECK(signed_pdu[9] == static_cast<Byte>(signed_pdu.size()));

    const VerificationResult accepted = verify_ok(verifier, signed_pdu);
    CHECK(accepted.key_id == 7);
    CHECK(accepted.family == PduFamily::Lsp);
    CHECK(!accepted.is_purge);
}

void test_rfc5310_reference_vector()
{
    Verifier verifier(make_chain(7, HashAlgorithm::Sha256, "topology-secret"));
    const Bytes signed_pdu =
        sign_ok(verifier, make_lsp(make_system_id(0x01), 1), 7);
    const auto layout = isis::security::parse_pdu_layout(signed_pdu);
    CHECK(layout.has_value());
    const TlvScan scan = isis::security::scan_tlvs(signed_pdu, *layout);
    const TlvView* auth_tlv = find_tlv(scan, 10);
    CHECK(auth_tlv != nullptr);
    const auto auth = isis::security::parse_auth_tlv(signed_pdu, *auth_tlv);
    CHECK(auth.has_value());

    const Bytes digest(
        signed_pdu.begin() + auth->digest_offset,
        signed_pdu.begin() + auth->digest_offset + auth->digest_length);
    CHECK(to_hex(digest) ==
          "2bf83fd6e0dceac55713b67a28f01025fad8340cca060642cd430c5aa9c7d807");
}

void test_authentication_rejects_tampering()
{
    Verifier verifier(make_chain(7, HashAlgorithm::Sha256, "topology-secret"));
    const Bytes body = make_tlv(128, {0xaa, 0xbb});
    Bytes signed_pdu =
        sign_ok(verifier, make_lsp(make_system_id(0x01), 1, 1200, body), 7);
    verify_ok(verifier, signed_pdu);

    Bytes tampered = signed_pdu;
    tampered[29] ^= 0x01U;
    verify_error(verifier, tampered, SecurityError::AuthenticationFailed);

    Bytes wrong_type = signed_pdu;
    const auto layout = isis::security::parse_pdu_layout(wrong_type);
    CHECK(layout.has_value());
    const TlvScan scan = isis::security::scan_tlvs(wrong_type, *layout);
    const TlvView* auth_tlv = find_tlv(scan, 10);
    CHECK(auth_tlv != nullptr);
    wrong_type[auth_tlv->value_offset] = 1;
    verify_error(verifier, wrong_type,
                 SecurityError::AuthenticationTypeUnsupported);

    Bytes wrong_key = signed_pdu;
    const TlvScan wrong_key_scan =
        isis::security::scan_tlvs(wrong_key, *layout);
    const TlvView* wrong_key_tlv = find_tlv(wrong_key_scan, 10);
    CHECK(wrong_key_tlv != nullptr);
    wrong_key[wrong_key_tlv->value_offset + 1] = 0x00;
    wrong_key[wrong_key_tlv->value_offset + 2] = 0x63;
    verify_error(verifier, wrong_key, SecurityError::KeyNotFound);

    Bytes missing = make_lsp(make_system_id(0x01), 1, 1200, body);
    verify_error(verifier, missing, SecurityError::AuthenticationMissing);

    Verifier wrong_algorithm(
        make_chain(7, HashAlgorithm::Sha1, "topology-secret"));
    verify_error(wrong_algorithm, signed_pdu,
                 SecurityError::DigestLengthMismatch);
}

void test_key_chain_rollover()
{
    const TimePoint start = at(100);
    const TimePoint switch_time = at(200);
    KeyChain chain({
        make_key(1, HashAlgorithm::Sha256, "old-secret", start, switch_time),
        make_key(2, HashAlgorithm::Sha512, "new-secret", switch_time,
                 TimePoint::max()),
    });
    Verifier verifier(std::move(chain));

    const Bytes first =
        sign_ok(verifier, make_lsp(make_system_id(0x01), 1), 1, at(150));
    verify_ok(verifier, first, at(150));
    verify_error(verifier, first, SecurityError::KeyExpired, switch_time);

    const Bytes second =
        sign_ok(verifier, make_lsp(make_system_id(0x01), 2), 2, switch_time);
    verify_ok(verifier, second, switch_time);

    const auto expired_sign =
        verifier.sign(make_lsp(make_system_id(0x01), 3), 1, switch_time);
    CHECK(!expired_sign.succeeded());
    CHECK(expired_sign.error == SecurityError::KeyExpired);

    const auto unknown_sign =
        verifier.sign(make_lsp(make_system_id(0x01), 4), 99, switch_time);
    CHECK(!unknown_sign.succeeded());
    CHECK(unknown_sign.error == SecurityError::KeyNotFound);

    KeyChain future_chain(
        {make_key(3, HashAlgorithm::Sha256, "future", at(300), at(400))});
    Verifier future(std::move(future_chain));
    const auto not_yet =
        future.sign(make_lsp(make_system_id(0x01), 1), 3, at(250));
    CHECK(!not_yet.succeeded());
    CHECK(not_yet.error == SecurityError::KeyNotYetValid);
}

void test_all_rfc5310_algorithms()
{
    struct Case {
        HashAlgorithm algorithm;
        std::uint16_t tlv_length;
    };
    const Case cases[] = {
        {HashAlgorithm::Sha1, 23},
        {HashAlgorithm::Sha224, 31},
        {HashAlgorithm::Sha256, 35},
        {HashAlgorithm::Sha384, 51},
        {HashAlgorithm::Sha512, 67},
    };

    for (const Case& item : cases) {
        Verifier verifier(make_chain(11, item.algorithm, "algorithm-key"));
        const Bytes signed_pdu =
            sign_ok(verifier, make_lsp(make_system_id(0x01), 1), 11);
        const auto layout = isis::security::parse_pdu_layout(signed_pdu);
        CHECK(layout.has_value());
        const TlvScan scan = isis::security::scan_tlvs(signed_pdu, *layout);
        const TlvView* auth_tlv = find_tlv(scan, 10);
        CHECK(auth_tlv != nullptr);
        CHECK(auth_tlv->length == item.tlv_length);
        verify_ok(verifier, signed_pdu);
    }
}

void test_lsp_sequence_progression()
{
    Verifier verifier(make_chain(7, HashAlgorithm::Sha256, "sequence-secret"));
    const Bytes body_a = make_tlv(128, {0x01, 0x02});
    const Bytes body_b = make_tlv(128, {0x03, 0x04});
    const SystemId origin = make_system_id(0x01);

    const Bytes seq0 = sign_ok(verifier, make_lsp(origin, 0, 1200, body_a), 7);
    verify_error(verifier, seq0, SecurityError::InvalidSequence);

    const Bytes seq1 = sign_ok(verifier, make_lsp(origin, 1, 1200, body_a), 7);
    const Bytes seq2 = sign_ok(verifier, make_lsp(origin, 2, 1200, body_a), 7);
    verify_ok(verifier, seq1);
    verify_ok(verifier, seq2);

    verify_error(verifier, seq1, SecurityError::StaleSequence);
    verify_error(verifier, seq2, SecurityError::ReplayedSequence);

    const Bytes changed_equal =
        sign_ok(verifier, make_lsp(origin, 2, 1200, body_b), 7);
    verify_error(verifier, changed_equal, SecurityError::ReplayedSequence);

    const Bytes lifetime_refresh =
        sign_ok(verifier, make_lsp(origin, 2, 100, body_a), 7);
    verify_ok(verifier, lifetime_refresh);

    // Level 1 and Level 2 LSP sequence spaces are independent.
    const Bytes level2 =
        sign_ok(verifier,
                make_lsp(origin, 1, 1200, body_a, PduType::Level2Lsp),
                7);
    verify_ok(verifier, level2);
}

void test_lsp_sequence_wrap_guard()
{
    VerifyOptions options;
    options.lsp_wrap_quarantine = std::chrono::seconds(2);
    Verifier verifier(make_chain(7, HashAlgorithm::Sha256, "wrap-secret"),
                      options);
    const SystemId origin = make_system_id(0x01);
    const Bytes body = make_tlv(128, {0x01});

    const Bytes maximum =
        sign_ok(verifier, make_lsp(origin, 0xffffffffU, 1200, body), 7);
    const Bytes restarted =
        sign_ok(verifier, make_lsp(origin, 1, 1200, body), 7);

    verify_ok(verifier, maximum, t0());
    verify_error(verifier, restarted, SecurityError::SequenceWrapBlocked,
                 t0() + std::chrono::seconds(1));
    verify_ok(verifier, restarted, t0() + std::chrono::seconds(2));

    const Bytes next = sign_ok(verifier, make_lsp(origin, 2, 1200, body), 7);
    verify_ok(verifier, next, t0() + std::chrono::seconds(2));
}

void test_snp_extended_sequence_and_replay()
{
    Verifier verifier(make_chain(9, HashAlgorithm::Sha256, "snp-secret"));
    const SystemId origin = make_system_id(0x02);

    const Bytes csnp_100 =
        sign_ok(verifier, make_snp(true, origin, make_esn(5, 100)), 9);
    const Bytes csnp_101 =
        sign_ok(verifier, make_snp(true, origin, make_esn(5, 101)), 9);
    const Bytes csnp_wrap =
        sign_ok(verifier, make_snp(true, origin, make_esn(6, 0)), 9);
    const Bytes csnp_old_essn =
        sign_ok(verifier, make_snp(true, origin, make_esn(4, 200)), 9);

    verify_ok(verifier, csnp_100, t0(), "link-a");
    verify_error(verifier, csnp_100, SecurityError::ReplayedSequence, t0(),
                 "link-a");
    verify_ok(verifier, csnp_101, t0(), "link-a");
    const Bytes csnp_stale =
        sign_ok(verifier, make_snp(true, origin, make_esn(5, 99)), 9);
    verify_error(verifier, csnp_stale, SecurityError::StaleSequence, t0(),
                 "link-a");
    verify_ok(verifier, csnp_wrap, t0(), "link-a");
    verify_error(verifier, csnp_old_essn, SecurityError::StaleSequence, t0(),
                 "link-a");

    // The same sequence is valid on a different link scope.
    verify_ok(verifier, csnp_100, t0(), "link-b");

    // CSNP, PSNP, and level are separate replay streams.
    const Bytes psnp_100 =
        sign_ok(verifier, make_snp(false, origin, make_esn(5, 100),
                                   PduType::Level1Psnp),
                9);
    verify_ok(verifier, psnp_100, t0(), "link-a");
    const Bytes l2_csnp =
        sign_ok(verifier, make_snp(true, origin, make_esn(5, 100),
                                   PduType::Level2Csnp),
                9);
    verify_ok(verifier, l2_csnp, t0(), "link-a");
}

void test_snp_sequence_policy_and_malformed_esn()
{
    VerifyOptions require_esn;
    require_esn.require_esn_for_snp = true;
    Verifier verifier(make_chain(9, HashAlgorithm::Sha256, "snp-secret"),
                      require_esn);
    const Bytes no_esn =
        sign_ok(verifier, make_snp(true, make_system_id(0x02), {}), 9);
    verify_error(verifier, no_esn, SecurityError::SnpSequenceRequired);

    Bytes duplicate_esn = make_esn(1, 1);
    const Bytes second_esn = make_esn(1, 2);
    duplicate_esn.insert(duplicate_esn.end(), second_esn.begin(),
                         second_esn.end());
    const Bytes malformed =
        sign_ok(verifier,
                make_snp(true, make_system_id(0x02), duplicate_esn), 9);
    verify_error(verifier, malformed, SecurityError::MalformedPdu);
}

void test_purge_source_authorization()
{
    const SystemId authorized = make_system_id(0x01);
    const SystemId forged = make_system_id(0x02);

    VerifyOptions options;
    options.purge_policy.allow(authorized);
    Verifier verifier(make_chain(7, HashAlgorithm::Sha256, "purge-secret"),
                      options);

    const Bytes authorized_purge =
        sign_ok(verifier, make_lsp(authorized, 1, 0), 7);
    const VerificationResult result = verify_ok(verifier, authorized_purge);
    CHECK(result.is_purge);

    const Bytes forged_purge =
        sign_ok(verifier, make_lsp(forged, 1, 0), 7);
    verify_error(verifier, forged_purge, SecurityError::PurgeNotAuthorized);

    VerifyOptions deny_all;
    Verifier closed(KeyChain({make_key(7, HashAlgorithm::Sha256,
                                      "purge-secret")}),
                    deny_all);
    verify_error(closed, authorized_purge, SecurityError::PurgeNotAuthorized);

    const Bytes no_authentication = make_lsp(authorized, 1, 0);
    verify_error(verifier, no_authentication,
                 SecurityError::AuthenticationMissing);

    const Bytes payload_purge =
        sign_ok(verifier,
                make_lsp(authorized, 1, 0, make_tlv(128, {0x01})), 7);
    verify_error(verifier, payload_purge, SecurityError::PurgeContainsPayload);
}

void test_purge_key_origin_binding()
{
    const SystemId origin_a = make_system_id(0x01);
    const SystemId origin_b = make_system_id(0x02);

    VerifyOptions options;
    options.purge_policy.allow(origin_a);
    options.purge_policy.key_origin_bindings[7] = origin_b;
    Verifier verifier(make_chain(7, HashAlgorithm::Sha256, "binding-secret"),
                      options);

    const Bytes purge = sign_ok(verifier, make_lsp(origin_a, 1, 0), 7);
    verify_error(verifier, purge, SecurityError::PurgeNotAuthorized);
}

void test_purge_sequence_and_resurrection()
{
    const SystemId origin = make_system_id(0x01);
    VerifyOptions options;
    options.purge_policy.allow(origin);
    Verifier verifier(make_chain(7, HashAlgorithm::Sha256, "purge-secret"),
                      options);

    const Bytes live = sign_ok(verifier, make_lsp(origin, 5, 1200), 7);
    verify_ok(verifier, live);

    const Bytes stale_purge = sign_ok(verifier, make_lsp(origin, 4, 0), 7);
    verify_error(verifier, stale_purge, SecurityError::StaleSequence);

    const Bytes same_sequence_purge = sign_ok(verifier, make_lsp(origin, 5, 0), 7);
    const VerificationResult purge_result = verify_ok(verifier, same_sequence_purge);
    CHECK(purge_result.is_purge);

    const Bytes resurrected = sign_ok(verifier, make_lsp(origin, 5, 1200), 7);
    verify_error(verifier, resurrected, SecurityError::ReplayedSequence);

    const Bytes higher_live = sign_ok(verifier, make_lsp(origin, 6, 1200), 7);
    verify_ok(verifier, higher_live);
}

void test_failed_authentication_does_not_advance_state()
{
    Verifier verifier(make_chain(7, HashAlgorithm::Sha256, "state-secret"));
    const SystemId origin = make_system_id(0x01);
    const Bytes body = make_tlv(128, {0x01, 0x02});
    const Bytes seq1 = sign_ok(verifier, make_lsp(origin, 1, 1200, body), 7);
    verify_ok(verifier, seq1);

    Bytes poisoned = sign_ok(verifier, make_lsp(origin, 100, 1200, body), 7);
    poisoned[29] ^= 0x80U;
    verify_error(verifier, poisoned, SecurityError::AuthenticationFailed);

    const Bytes seq2 = sign_ok(verifier, make_lsp(origin, 2, 1200, body), 7);
    verify_ok(verifier, seq2);
}

void test_layout_and_duplicate_authentication()
{
    const Bytes lsp = make_lsp(make_system_id(0x01), 1);
    const auto layout = isis::security::parse_pdu_layout(lsp);
    CHECK(layout.has_value());
    CHECK(layout->family == PduFamily::Lsp);
    CHECK(layout->level == IsoLevel::Level1);
    CHECK(layout->tlv_offset == 27);

    const auto l2 = isis::security::parse_pdu_layout(
        make_lsp(make_system_id(0x01), 1, 1200, {}, PduType::Level2Lsp));
    CHECK(l2.has_value());
    CHECK(l2->level == IsoLevel::Level2);

    const Bytes csnp =
        make_snp(true, make_system_id(0x02), make_esn(1, 1));
    const auto csnp_layout = isis::security::parse_pdu_layout(csnp);
    CHECK(csnp_layout.has_value());
    CHECK(csnp_layout->tlv_offset == 24);

    const Bytes psnp =
        make_snp(false, make_system_id(0x02), make_esn(1, 1),
                 PduType::Level1Psnp);
    const auto psnp_layout = isis::security::parse_pdu_layout(psnp);
    CHECK(psnp_layout.has_value());
    CHECK(psnp_layout->tlv_offset == 16);

    const Bytes too_short = Bytes{0x83, 0, 1, 6, 18};
    CHECK(!isis::security::parse_pdu_layout(too_short).has_value());

    Verifier verifier(make_chain(7, HashAlgorithm::Sha256, "duplicate-secret"));
    const Bytes signed_lsp = sign_ok(verifier, lsp, 7);
    const auto signed_layout = isis::security::parse_pdu_layout(signed_lsp);
    CHECK(signed_layout.has_value());
    const TlvScan scan =
        isis::security::scan_tlvs(signed_lsp, *signed_layout);
    const TlvView* auth_tlv = find_tlv(scan, 10);
    CHECK(auth_tlv != nullptr);

    Bytes duplicate = signed_lsp;
    const Bytes auth_bytes(
        signed_lsp.begin() + auth_tlv->offset,
        signed_lsp.begin() + auth_tlv->offset + 2 + auth_tlv->length);
    duplicate.insert(duplicate.end(), auth_bytes.begin(), auth_bytes.end());
    set_declared_length(duplicate);
    verify_error(verifier, duplicate, SecurityError::AuthenticationDuplicate);

    const auto re_sign = verifier.sign(signed_lsp, 7, t0());
    CHECK(!re_sign.succeeded());
    CHECK(re_sign.error == SecurityError::AuthenticationDuplicate);
}

void test_lsp_id_parsing()
{
    const SystemId origin = make_system_id(0x01);
    const Bytes lsp = make_lsp(origin, 1, 1200, {}, PduType::Level1Lsp, 0x1234,
                               0x22, 0x07);
    const auto layout = isis::security::parse_pdu_layout(lsp);
    CHECK(layout.has_value());
    const auto id = isis::security::parse_lsp_id(lsp, *layout);
    CHECK(id.has_value());
    CHECK(id->system_id == origin);
    CHECK(id->pseudonode_id == 0x22);
    CHECK(id->fragment == 0x07);
}

} // namespace

int main()
{
    const std::vector<std::pair<std::string, std::function<void()>>> tests = {
        {"digest vectors", test_digest_vectors},
        {"hmac vectors", test_hmac_vectors},
        {"auth TLV and verification", test_auth_tlv_and_verification},
        {"RFC 5310 reference vector", test_rfc5310_reference_vector},
        {"authentication rejects tampering",
         test_authentication_rejects_tampering},
        {"key chain rollover", test_key_chain_rollover},
        {"all RFC 5310 algorithms", test_all_rfc5310_algorithms},
        {"LSP sequence progression", test_lsp_sequence_progression},
        {"LSP sequence wrap guard", test_lsp_sequence_wrap_guard},
        {"SNP extended sequence and replay", test_snp_extended_sequence_and_replay},
        {"SNP sequence policy and malformed ESN",
         test_snp_sequence_policy_and_malformed_esn},
        {"purge source authorization", test_purge_source_authorization},
        {"purge key origin binding", test_purge_key_origin_binding},
        {"purge sequence and resurrection", test_purge_sequence_and_resurrection},
        {"failed authentication does not advance state",
         test_failed_authentication_does_not_advance_state},
        {"layout and duplicate authentication",
         test_layout_and_duplicate_authentication},
        {"LSP ID parsing", test_lsp_id_parsing},
    };

    std::size_t failures = 0;
    for (const auto& test : tests) {
        try {
            test.second();
            std::cout << "[PASS] " << test.first << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "[FAIL] " << test.first << ": " << error.what()
                      << '\n';
        }
    }

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << tests.size() << " tests passed\n";
    return 0;
}
