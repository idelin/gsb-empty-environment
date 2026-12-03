#include "isis/security/verifier.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace isis::security {
namespace {

constexpr Byte kApad[4] = {0x87U, 0x8fU, 0xe1U, 0xf3U};

std::uint16_t load_be16(const Byte* data) noexcept
{
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[0]) << 8U) |
        static_cast<std::uint16_t>(data[1]));
}

std::uint32_t load_be32(const Byte* data) noexcept
{
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

void store_be16(Bytes& output, std::uint16_t value)
{
    output.push_back(static_cast<Byte>(value >> 8U));
    output.push_back(static_cast<Byte>(value));
}

bool is_supported_type(Byte type) noexcept
{
    return type == static_cast<Byte>(PduType::Level1Lsp) ||
           type == static_cast<Byte>(PduType::Level2Lsp) ||
           type == static_cast<Byte>(PduType::Level1Csnp) ||
           type == static_cast<Byte>(PduType::Level2Csnp) ||
           type == static_cast<Byte>(PduType::Level1Psnp) ||
           type == static_cast<Byte>(PduType::Level2Psnp);
}

VerificationResult failure(SecurityError error, PduFamily family,
                           std::uint16_t key_id, std::string detail)
{
    VerificationResult result;
    result.accepted = false;
    result.error = error;
    result.key_id = key_id;
    result.family = family;
    result.detail = std::move(detail);
    return result;
}

SecurityError key_status_error(KeyLookupStatus status) noexcept
{
    switch (status) {
    case KeyLookupStatus::Unknown:
        return SecurityError::KeyNotFound;
    case KeyLookupStatus::NotYetValid:
        return SecurityError::KeyNotYetValid;
    case KeyLookupStatus::Expired:
        return SecurityError::KeyExpired;
    case KeyLookupStatus::Found:
        return SecurityError::None;
    }
    return SecurityError::KeyNotFound;
}

Bytes canonical_for_mac(const Bytes& pdu, const PduLayout& layout,
                        const AuthTlvView& auth, std::size_t digest_length)
{
    Bytes canonical(pdu.begin(), pdu.begin() + layout.effective_length);
    for (std::size_t i = 0; i < digest_length; ++i) {
        canonical[auth.digest_offset + i] = kApad[i % 4];
    }
    if (layout.family == PduFamily::Lsp) {
        canonical[layout.remaining_lifetime_offset] = 0;
        canonical[layout.remaining_lifetime_offset + 1] = 0;
        canonical[layout.checksum_offset] = 0;
        canonical[layout.checksum_offset + 1] = 0;
    }
    return canonical;
}

SecurityError map_lsp_status(LspReplayStatus status, std::string& detail)
{
    switch (status) {
    case LspReplayStatus::AcceptedNew:
    case LspReplayStatus::AcceptedLifetimeUpdate:
    case LspReplayStatus::AcceptedPurge:
    case LspReplayStatus::AcceptedAfterWrap:
        return SecurityError::None;
    case LspReplayStatus::Stale:
        detail = "LSP sequence is older than the accepted value";
        return SecurityError::StaleSequence;
    case LspReplayStatus::Replay:
        detail = "LSP sequence/content was already accepted";
        return SecurityError::ReplayedSequence;
    case LspReplayStatus::WrapQuarantine:
        detail = "32-bit LSP sequence wrap is still inside the quarantine window";
        return SecurityError::SequenceWrapBlocked;
    case LspReplayStatus::InvalidSequence:
        detail = "LSP sequence zero is invalid";
        return SecurityError::InvalidSequence;
    }
    return SecurityError::InvalidSequence;
}

SecurityError map_snp_status(SnpReplayStatus status, std::string& detail)
{
    switch (status) {
    case SnpReplayStatus::Accepted:
        return SecurityError::None;
    case SnpReplayStatus::Stale:
        detail = "SNP extended sequence is older than the accepted value";
        return SecurityError::StaleSequence;
    case SnpReplayStatus::Replay:
        detail = "SNP extended sequence was already accepted";
        return SecurityError::ReplayedSequence;
    case SnpReplayStatus::InvalidSequence:
        detail = "SNP extended sequence is invalid";
        return SecurityError::InvalidSequence;
    }
    return SecurityError::InvalidSequence;
}

SignResult sign_failure(SecurityError error, std::string detail)
{
    SignResult result;
    result.error = error;
    result.detail = std::move(detail);
    return result;
}

SignResult sign_with_key(const KeyEntry& key, const Bytes& pdu,
                         TimePoint /*now*/)
{
    auto layout = parse_pdu_layout(pdu);
    if (!layout) {
        if (pdu.size() >= 5 && is_supported_type(pdu[4])) {
            return sign_failure(SecurityError::MalformedPdu,
                                "IS-IS PDU header or declared length is invalid");
        }
        return sign_failure(SecurityError::UnsupportedPdu,
                            "only L1/L2 LSP, CSNP, and PSNP are supported");
    }

    const TlvScan scan = scan_tlvs(pdu, *layout);
    if (!scan.complete) {
        return sign_failure(SecurityError::MalformedPdu,
                            "malformed IS-IS TLV chain");
    }
    for (const TlvView& tlv : scan.tlvs) {
        if (tlv.type == kAuthenticationTlvType) {
            return sign_failure(SecurityError::AuthenticationDuplicate,
                                "input PDU already contains an authentication TLV");
        }
    }

    const std::size_t digest_length = digest_bytes(key.algorithm);
    if (digest_length == 0 || digest_length + 3 > 0xffU) {
        return sign_failure(SecurityError::DigestLengthMismatch,
                            "unsupported authentication algorithm");
    }

    const std::size_t tlv_size = 2 + 3 + digest_length;
    const std::size_t new_length = layout->effective_length + tlv_size;
    if (new_length > 0xffffU) {
        return sign_failure(SecurityError::MalformedPdu,
                            "signed PDU exceeds the 16-bit IS-IS PDU length");
    }

    Bytes output(pdu.begin(), pdu.begin() + layout->effective_length);
    output[8] = static_cast<Byte>(new_length >> 8U);
    output[9] = static_cast<Byte>(new_length);

    output.push_back(kAuthenticationTlvType);
    output.push_back(static_cast<Byte>(3 + digest_length));
    output.push_back(kCryptoAuthenticationType);
    store_be16(output, key.key_id);
    const std::size_t digest_offset = output.size();
    output.resize(output.size() + digest_length, 0);

    Bytes canonical = output;
    for (std::size_t i = 0; i < digest_length; ++i) {
        canonical[digest_offset + i] = kApad[i % 4];
    }
    if (layout->family == PduFamily::Lsp) {
        canonical[layout->remaining_lifetime_offset] = 0;
        canonical[layout->remaining_lifetime_offset + 1] = 0;
        canonical[layout->checksum_offset] = 0;
        canonical[layout->checksum_offset + 1] = 0;
    }

    const Bytes mac = hmac(key.algorithm, key.key, canonical);
    for (std::size_t i = 0; i < digest_length; ++i) {
        output[digest_offset + i] = mac[i];
    }

    SignResult result;
    result.pdu = std::move(output);
    return result;
}

} // namespace

const char* to_string(SecurityError error) noexcept
{
    switch (error) {
    case SecurityError::None:
        return "none";
    case SecurityError::MalformedPdu:
        return "malformed-pdu";
    case SecurityError::UnsupportedPdu:
        return "unsupported-pdu";
    case SecurityError::AuthenticationMissing:
        return "authentication-missing";
    case SecurityError::AuthenticationDuplicate:
        return "authentication-duplicate";
    case SecurityError::AuthenticationTypeUnsupported:
        return "authentication-type-unsupported";
    case SecurityError::KeyNotFound:
        return "key-not-found";
    case SecurityError::KeyNotYetValid:
        return "key-not-yet-valid";
    case SecurityError::KeyExpired:
        return "key-expired";
    case SecurityError::DigestLengthMismatch:
        return "digest-length-mismatch";
    case SecurityError::AuthenticationFailed:
        return "authentication-failed";
    case SecurityError::InvalidSequence:
        return "invalid-sequence";
    case SecurityError::StaleSequence:
        return "stale-sequence";
    case SecurityError::ReplayedSequence:
        return "replayed-sequence";
    case SecurityError::SequenceWrapBlocked:
        return "sequence-wrap-blocked";
    case SecurityError::SnpSequenceRequired:
        return "snp-sequence-required";
    case SecurityError::PurgeNotAuthorized:
        return "purge-not-authorized";
    case SecurityError::PurgeContainsPayload:
        return "purge-contains-payload";
    }
    return "unknown";
}

void PurgePolicy::allow(SystemId origin)
{
    allowed_origins.insert(origin);
}

bool PurgePolicy::permits(const SystemId& origin,
                          std::uint16_t key_id) const noexcept
{
    if (allowed_origins.find(origin) == allowed_origins.end()) {
        return false;
    }

    const auto binding = key_origin_bindings.find(key_id);
    if (binding != key_origin_bindings.end() && binding->second != origin) {
        return false;
    }
    return true;
}

Verifier::Verifier(KeyChain keys, VerifyOptions options)
    : keys_(std::move(keys)),
      options_(std::move(options)),
      replay_(options_.lsp_wrap_quarantine)
{
}

VerificationResult Verifier::verify(const Bytes& pdu,
                                    TimePoint now,
                                    const std::string& replay_scope)
{
    auto layout = parse_pdu_layout(pdu);
    if (!layout) {
        if (pdu.size() >= 5 && !is_supported_type(pdu[4])) {
            return failure(SecurityError::UnsupportedPdu,
                           PduFamily::Unsupported, 0,
                           "only L1/L2 LSP, CSNP, and PSNP are supported");
        }
        return failure(SecurityError::MalformedPdu,
                       PduFamily::Unsupported, 0,
                       "IS-IS PDU header or declared length is invalid");
    }

    const TlvScan scan = scan_tlvs(pdu, *layout);
    if (!scan.complete) {
        return failure(SecurityError::MalformedPdu, layout->family, 0,
                       "malformed IS-IS TLV chain");
    }

    std::vector<const TlvView*> auth_tlvs;
    for (const TlvView& tlv : scan.tlvs) {
        if (tlv.type == kAuthenticationTlvType) {
            auth_tlvs.push_back(&tlv);
        }
    }
    if (auth_tlvs.empty()) {
        return failure(SecurityError::AuthenticationMissing, layout->family, 0,
                       "authentication TLV is required");
    }
    if (auth_tlvs.size() != 1) {
        return failure(SecurityError::AuthenticationDuplicate,
                       layout->family, 0,
                       "exactly one authentication TLV is permitted");
    }

    const auto auth = parse_auth_tlv(pdu, *auth_tlvs.front());
    if (!auth) {
        return failure(SecurityError::MalformedPdu, layout->family, 0,
                       "authentication TLV is truncated");
    }
    if (auth->auth_type != kCryptoAuthenticationType) {
        return failure(SecurityError::AuthenticationTypeUnsupported,
                       layout->family, auth->key_id,
                       "RFC 5310 CRYPTO_AUTH type 3 is required");
    }

    const KeyLookupResult lookup = keys_.lookup(auth->key_id, now);
    if (lookup.status != KeyLookupStatus::Found || lookup.entry == nullptr) {
        return failure(key_status_error(lookup.status), layout->family,
                       auth->key_id, "key ID is not active in the key chain");
    }

    const std::size_t expected_digest = digest_bytes(lookup.entry->algorithm);
    if (auth->digest_length != expected_digest) {
        return failure(SecurityError::DigestLengthMismatch, layout->family,
                       auth->key_id,
                       "authentication value length does not match key algorithm");
    }

    const Bytes canonical =
        canonical_for_mac(pdu, *layout, *auth, auth->digest_length);
    const Bytes received(pdu.begin() + auth->digest_offset,
                         pdu.begin() + auth->digest_offset +
                             auth->digest_length);
    const Bytes expected =
        hmac(lookup.entry->algorithm, lookup.entry->key, canonical);
    if (!constant_time_equal(received, expected)) {
        return failure(SecurityError::AuthenticationFailed, layout->family,
                       auth->key_id, "HMAC authentication value mismatch");
    }

    const bool purge = is_purge_lsp(pdu, *layout);

    if (layout->family == PduFamily::Lsp) {
        const auto lsp_id = parse_lsp_id(pdu, *layout);
        if (!lsp_id) {
            return failure(SecurityError::MalformedPdu, layout->family,
                           auth->key_id, "truncated LSP ID");
        }

        if (purge) {
            if (scan.tlvs.size() != 1) {
                return failure(SecurityError::PurgeContainsPayload,
                               layout->family, auth->key_id,
                               "a purge may contain only the authentication TLV");
            }
            if (!options_.purge_policy.permits(lsp_id->system_id,
                                               auth->key_id)) {
                return failure(SecurityError::PurgeNotAuthorized,
                               layout->family, auth->key_id,
                               "LSP origin is not authorized to purge");
            }
        }

        if (options_.enforce_lsp_replay) {
            const std::uint32_t sequence =
                load_be32(pdu.data() + layout->sequence_offset);
            const std::uint16_t checksum =
                load_be16(pdu.data() + layout->checksum_offset);
            const std::uint16_t lifetime =
                load_be16(pdu.data() + layout->remaining_lifetime_offset);
            const LspReplayStatus status = replay_.observe_lsp(
                layout->level, *lsp_id, sequence, checksum, lifetime, received,
                now);
            std::string detail;
            const SecurityError error = map_lsp_status(status, detail);
            if (error != SecurityError::None) {
                return failure(error, layout->family, auth->key_id,
                               std::move(detail));
            }
        }
    } else {
        const EsnLookup esn = find_extended_sequence(pdu, scan);
        if (esn.present && !esn.valid) {
            return failure(SecurityError::MalformedPdu, layout->family,
                           auth->key_id,
                           "extended sequence TLV is malformed or duplicated");
        }
        if (!esn.present && options_.require_esn_for_snp) {
            return failure(SecurityError::SnpSequenceRequired,
                           layout->family, auth->key_id,
                           "SNP requires an extended sequence TLV");
        }
        if (esn.present && options_.enforce_snp_replay) {
            const auto origin = parse_source_id(pdu, *layout);
            if (!origin) {
                return failure(SecurityError::MalformedPdu, layout->family,
                               auth->key_id, "truncated SNP source ID");
            }
            const SnpReplayStatus status = replay_.observe_snp(
                *origin, layout->level, layout->family, replay_scope,
                esn.sequence, now);
            std::string detail;
            const SecurityError error = map_snp_status(status, detail);
            if (error != SecurityError::None) {
                return failure(error, layout->family, auth->key_id,
                               std::move(detail));
            }
        }
    }

    VerificationResult result;
    result.accepted = true;
    result.error = SecurityError::None;
    result.key_id = auth->key_id;
    result.family = layout->family;
    result.is_purge = purge;
    result.detail = purge ? "authenticated purge accepted" : "accepted";
    return result;
}

SignResult Verifier::sign(const Bytes& pdu_without_authentication,
                          std::uint16_t key_id,
                          TimePoint now) const
{
    const KeyLookupResult lookup = keys_.lookup(key_id, now);
    if (lookup.status != KeyLookupStatus::Found || lookup.entry == nullptr) {
        const SecurityError error = key_status_error(lookup.status);
        return sign_failure(error, "signing key ID is not active");
    }
    return sign_with_key(*lookup.entry, pdu_without_authentication, now);
}

SignResult Verifier::sign_with_active_key(
    const Bytes& pdu_without_authentication,
    TimePoint now) const
{
    const KeyEntry* key = keys_.newest_active(now);
    if (key == nullptr) {
        return sign_failure(SecurityError::KeyNotFound,
                            "no active signing key in the key chain");
    }
    return sign_with_key(*key, pdu_without_authentication, now);
}

KeyChain& Verifier::keys() noexcept
{
    return keys_;
}

const KeyChain& Verifier::keys() const noexcept
{
    return keys_;
}

const VerifyOptions& Verifier::options() const noexcept
{
    return options_;
}

VerifyOptions& Verifier::options() noexcept
{
    return options_;
}

SequenceTracker& Verifier::replay_state() noexcept
{
    return replay_;
}

const SequenceTracker& Verifier::replay_state() const noexcept
{
    return replay_;
}

} // namespace isis::security
