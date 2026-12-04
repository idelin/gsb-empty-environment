#pragma once

#include "krb_fast/crypto.hpp"
#include "krb_fast/kerberos.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace krb_fast {

// Stable, machine-readable verdict codes. The unit tests assert on these so
// that every attack class has a precise, actionable disposition.
enum class VerifyError {
    Ok = 0,
    DerMalformed,                 // strict DER / structure parse failure
    UnsupportedMessage,            // not a KDC-REQ/REP or FAST envelope
    FastStripped,                  // enforce policy: PA-FX-FAST removed
    FastEnvelopeMissing,           // no FAST envelope while policy is permissive
    UnsupportedChecksumType,       // req/finished checksum type outside 15/16
    ArmorKeyUnavailable,           // host did not supply resolvable armor key material
    ArmorDerivationFailed,         // injected CF2 callback failed
    ReqChecksumMismatch,           // req-checksum does not bind outer KDC-REQ-BODY
    EncFastReqDecryptFailed,       // enc-fast-req decrypt/integrity failure
    WeakEtypeInInnerBody,          // inner etype list contains DES/RC4
    BodySplitMismatch,             // outer vs inner req-body security fields diverge
    FastReplyEnvelopeMissing,      // PA-FX-FAST-REPLY has no enc-fast-rep choice
    FastReplyDecryptFailed,        // enc-fast-rep decrypt/integrity failure
    NonceMismatch,                 // KrbFastResponse.nonce != outer body nonce
    FinishedMissing,               // required KrbFastFinished absent
    FinishedTimeUnparseable,       // finished timestamp not a valid KerberosTime
    FinishedTimestampSkew,         // finished timestamp outside allowed window
    FinishedIdentityMismatch,      // finished crealm/cname disagree with request
    TicketChecksumMismatch,        // finished ticket-checksum does not match ticket
    ReplyKeyMaterialMissing,       // strengthen-key present but base reply key absent
    ReplyKeyDerivationFailed,      // injected CF2 for reply key failed
    CryptoCallbackFailed,          // generic crypto engine failure
    InvalidArgument,
};

struct Failure {
    VerifyError code = VerifyError::Ok;
    std::string stage;
    std::string detail;

    std::string message() const;
};

struct VerifyOptions {
    // When true, an outer KDC-REQ without a PA-FX-FAST (136) padata entry is
    // rejected as a FAST downgrade/stripping attempt (the gateway "FAST
    // required" posture, cf. MS-KILE RequireFAST / RFC 6113 policy).
    bool enforce_fast = true;

    // Encryption types forbidden inside the tunneled KrbFastReq.req-body.
    // Default blocks DES (1/2/3) and RC4-HMAC (23/24).
    std::vector<std::int32_t> forbidden_etypes = {
        kEtypeDesCbcCrc, kEtypeDesCbcMd4, kEtypeDesCbcMd5,
        kEtypeRc4Hmac, kEtypeRc4HmacExp};

    // Reference clock for KrbFastFinished skew checks (Unix seconds).
    // 0 => use the system clock.
    std::int64_t now_epoch_seconds = 0;
    std::int64_t finished_skew_seconds = 300;  // RFC 4120 default 5-minute skew

    bool require_finished = true;
    bool require_nonce_match = true;
    bool check_body_consistency = true;
    bool enforce_aes_checksum_types = true;  // cksumtype must be 15/16
};

// Host-resolved request material. The gateway obtains the Armor Key
// (armor ticket session key) through its own KDC/key store; the explicit
// per-conversation subkey carried in PA-FX-FAST-ARMOR.armor-key is combined
// with it via KRB-FX-CF2 inside the library. Alternatively the host may supply
// the already-derived channel armor key directly.
struct FastRequestMaterial {
    Bytes outer_kdc_req_der;  // full AS-REQ/TGS-REQ message (APPLICATION tag ok)
    Key armor_ticket_key;     // "Armor Key" from the armor ticket / host resolver
    std::optional<Key> prederived_armor_key;
};

struct FastReplyMaterial {
    Bytes fast_reply_der;   // PA-FX-FAST-REPLY pa-value (CHOICE DER)
    Bytes ticket_der;        // raw Ticket TLV covered by KrbFastFinished.ticket-checksum
    Key base_reply_key;      // pre-strengthen RFC 4120 reply key (existing_key)
    bool has_base_reply_key = false;
};

struct VerificationReport {
    bool ok = false;
    std::vector<Failure> failures;

    // Parsed / derived artifacts, populated as stages succeed.
    std::optional<KdcRequest> outer_request;
    std::optional<PafxFastRequest> fast_request;
    std::optional<KrbFastReq> fast_req;
    std::optional<PafxFastReply> fast_reply;
    std::optional<KrbFastResponse> fast_response;
    std::optional<Key> armor_key;
    std::optional<Key> reply_key;
    std::optional<std::uint32_t> outer_nonce;
    std::optional<std::int64_t> finished_epoch_seconds;
    std::vector<std::int32_t> inner_etypes;

    bool hasFailure(VerifyError code) const;
    bool hasStageFailure(const std::string& stage) const;
    std::string summary() const;
};

// One-shot offline arbitration of a paired FAST request/reply exchange.
// Never throws for protocol/malformed input: all verdicts are returned in the
// report. Crypto engine callbacks may return failures instead of throwing.
VerificationReport verifyFastExchange(ICryptoEngine& crypto,
                                       const FastRequestMaterial& request,
                                       const FastReplyMaterial& reply,
                                       const VerifyOptions& options = {});

// Request-only stage: parse outer KDC-REQ, enforce FAST presence, derive the
// armor key, verify req-checksum over the exact outer body DER, decrypt and
// parse KrbFastReq, and apply etype / split-view policy.
VerificationReport verifyFastRequest(ICryptoEngine& crypto,
                                      const FastRequestMaterial& request,
                                      const VerifyOptions& options = {});

// Reply-only stage. `expected_nonce` is the outer KDC-REQ-BODY.nonce.
VerificationReport verifyFastReply(ICryptoEngine& crypto,
                                    const FastReplyMaterial& reply,
                                    const Key& armor_key,
                                    std::optional<std::uint32_t> expected_nonce,
                                    const VerifyOptions& options = {});

// Policy helper: true iff the outer message contains a PA-FX-FAST (136)
// padata entry and parses far enough to expose it.
bool containsFastPadata(ByteSpan outer_kdc_req_message);

// Human-readable name for a verdict code.
const char* verifyErrorName(VerifyError code);

}  // namespace krb_fast
