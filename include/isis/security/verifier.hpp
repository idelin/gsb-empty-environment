#pragma once

#include "isis/security/bytes.hpp"
#include "isis/security/key_chain.hpp"
#include "isis/security/pdu.hpp"
#include "isis/security/sequence.hpp"

#include <chrono>
#include <cstdint>
#include <map>
#include <set>
#include <string>

namespace isis::security {

enum class SecurityError : std::uint8_t {
    None,
    MalformedPdu,
    UnsupportedPdu,
    AuthenticationMissing,
    AuthenticationDuplicate,
    AuthenticationTypeUnsupported,
    KeyNotFound,
    KeyNotYetValid,
    KeyExpired,
    DigestLengthMismatch,
    AuthenticationFailed,
    InvalidSequence,
    StaleSequence,
    ReplayedSequence,
    SequenceWrapBlocked,
    SnpSequenceRequired,
    PurgeNotAuthorized,
    PurgeContainsPayload,
};

const char* to_string(SecurityError error) noexcept;

struct PurgePolicy {
    // Secure default: no system is permitted to purge.  The operator must
    // explicitly permit the system IDs whose own LSPs may be purged.
    std::set<SystemId> allowed_origins;

    // Optional stronger binding between an authentication key ID and the
    // origin system ID permitted to use it for purging.
    std::map<std::uint16_t, SystemId> key_origin_bindings;

    void allow(SystemId origin);
    bool permits(const SystemId& origin, std::uint16_t key_id) const noexcept;
};

struct VerifyOptions {
    bool enforce_lsp_replay = true;
    bool enforce_snp_replay = true;
    bool require_esn_for_snp = false;
    std::chrono::seconds lsp_wrap_quarantine{1260};
    PurgePolicy purge_policy;
};

struct VerificationResult {
    bool accepted = false;
    SecurityError error = SecurityError::None;
    std::uint16_t key_id = 0;
    PduFamily family = PduFamily::Unsupported;
    bool is_purge = false;
    std::string detail;
};

struct SignResult {
    SecurityError error = SecurityError::None;
    Bytes pdu;
    std::string detail;

    bool succeeded() const noexcept { return error == SecurityError::None; }
};

class Verifier {
public:
    explicit Verifier(KeyChain keys, VerifyOptions options = {});

    VerificationResult verify(const Bytes& pdu,
                              TimePoint now,
                              const std::string& replay_scope = {});

    SignResult sign(const Bytes& pdu_without_authentication,
                    std::uint16_t key_id,
                    TimePoint now) const;

    SignResult sign_with_active_key(const Bytes& pdu_without_authentication,
                                    TimePoint now) const;

    KeyChain& keys() noexcept;
    const KeyChain& keys() const noexcept;

    const VerifyOptions& options() const noexcept;
    VerifyOptions& options() noexcept;

    SequenceTracker& replay_state() noexcept;
    const SequenceTracker& replay_state() const noexcept;

private:
    KeyChain keys_;
    VerifyOptions options_;
    SequenceTracker replay_;
};

} // namespace isis::security
