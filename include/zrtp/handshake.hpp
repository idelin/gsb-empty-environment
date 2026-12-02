#ifndef ZRTP_HANDSHAKE_HPP
#define ZRTP_HANDSHAKE_HPP

#include <optional>
#include <string>
#include <vector>

#include "bytes.hpp"
#include "crypto.hpp"
#include "error.hpp"
#include "key_derivation.hpp"
#include "messages.hpp"
#include "retained_secret.hpp"
#include "wire.hpp"

namespace zrtp {

enum class Speaker {
    Initiator,
    Responder
};

enum class HandshakeState {
    AwaitingHellos,
    AwaitingCommit,
    AwaitingDhPart1,
    AwaitingDhPart2,
    AwaitingConfirm1,
    AwaitingConfirm2,
    Complete,
    Failed
};

struct VerifierConfig {
    CryptoCallbacks crypto;
    std::optional<Zid> local_zid;
    std::optional<Zid> expected_peer_zid;
    Bytes dh_result;
    Bytes supplied_s0;
    RetainedSecretCache* retained_secrets = nullptr;
    ReplayGuard* replay_guard = nullptr;
    bool require_retained_secret = false;
    DerivationOptions derivation_options{};
};

struct VerifiedHandshake {
    Zid initiator_zid{};
    Zid responder_zid{};
    Digest total_hash{};
    Bytes s0;
    DerivedKeys keys;
    bool retained_secret_matched = false;
};

class HandshakeVerifier {
public:
    explicit HandshakeVerifier(VerifierConfig config);

    Status ingest(Speaker speaker, const Packet& packet);

    // For RFC 6189's encrypted Confirm body. The host decrypts the body with
    // zrtpkeyr/zrtpkeyi and supplies the recovered H0, flags and cache expiry.
    // A plaintext verification-profile Confirm does not need this overload.
    Status ingest_confirm(Speaker speaker, const Packet& packet,
                          const Digest& h0, std::uint32_t flags_word,
                          std::uint32_t cache_expiry = 0);

    Status provide_dh_result(ByteView dh_result);
    Status provide_s0(ByteView s0);

    HandshakeState state() const noexcept { return state_; }
    bool complete() const noexcept { return state_ == HandshakeState::Complete; }

    const std::optional<HelloMessage>& initiator_hello() const noexcept {
        return hello_i_;
    }
    const std::optional<HelloMessage>& responder_hello() const noexcept {
        return hello_r_;
    }
    const std::optional<CommitMessage>& commit() const noexcept {
        return commit_;
    }
    const std::optional<DhPartMessage>& initiator_dhpart() const noexcept {
        return dh_i_;
    }
    const std::optional<DhPartMessage>& responder_dhpart() const noexcept {
        return dh_r_;
    }
    const std::optional<ConfirmMessage>& initiator_confirm() const noexcept {
        return confirm_i_;
    }
    const std::optional<ConfirmMessage>& responder_confirm() const noexcept {
        return confirm_r_;
    }

    // Derivation is impossible until the complete four-level chain and both
    // Confirm messages have been verified.
    Result<DerivedKeys> derive_keys();
    Result<Bytes> new_retained_secret() const;
    Result<VerifiedHandshake> verified_handshake() const;

private:
    VerifierConfig config_;
    HandshakeState state_ = HandshakeState::AwaitingHellos;
    bool failed_ = false;

    std::optional<Packet> raw_hello_i_;
    std::optional<Packet> raw_hello_r_;
    std::optional<Packet> raw_commit_;
    std::optional<Packet> raw_dh_i_;
    std::optional<Packet> raw_dh_r_;
    std::optional<Packet> raw_confirm_i_;
    std::optional<Packet> raw_confirm_r_;

    std::optional<HelloMessage> hello_i_;
    std::optional<HelloMessage> hello_r_;
    std::optional<CommitMessage> commit_;
    std::optional<DhPartMessage> dh_i_;
    std::optional<DhPartMessage> dh_r_;
    std::optional<ConfirmMessage> confirm_i_;
    std::optional<ConfirmMessage> confirm_r_;

    bool retained_secret_matched_ = false;
    Bytes matched_s1_;
    std::optional<Digest> total_hash_;
    std::optional<DerivedKeys> derived_keys_;
    std::optional<Bytes> s0_;

    Status fail(ErrorCode code, std::string message,
                std::size_t offset = 0);
    Status accept_hello(Speaker speaker, const Packet& packet);
    Status accept_commit(Speaker speaker, const Packet& packet);
    Status accept_dh_part1(const Packet& packet);
    Status accept_dh_part2(const Packet& packet);
    Status accept_confirm1(const Packet& packet, const ConfirmMessage& confirm);
    Status accept_confirm2(const Packet& packet, const ConfirmMessage& confirm);
    Status select_retained_secret();
    Status ensure_internal_keys();
    Status decrypt_rfc_confirm(Speaker speaker, ConfirmMessage& confirm);
    void remember_confirm(const Packet& packet, const ConfirmMessage& confirm,
                          Speaker speaker);
    Result<DerivedKeys> derive_from_secret() const;
};

struct CommitTieResult {
    enum class Winner { First, Second };
    Winner winner = Winner::First;
    bool decided_by_zid = false;
};

// RFC 6189 commit contention: DH beats Preshared, a non-MITM Preshared commit
// beats an MITM one, otherwise the larger hvi wins. Identical hvi values use
// the larger 96-bit ZID as a deterministic fallback.
Result<CommitTieResult> arbitrate_commit_conflict(
    const CommitMessage& first, const HelloFlags& first_hello_flags,
    const CommitMessage& second, const HelloFlags& second_hello_flags);
Result<CommitTieResult> arbitrate_commit_conflict(
    const Packet& first_packet, const HelloFlags& first_hello_flags,
    const Packet& second_packet, const HelloFlags& second_hello_flags,
    const CryptoCallbacks& crypto = {});

int compare_zid(const Zid& lhs, const Zid& rhs) noexcept;
int compare_digest(const Digest& lhs, const Digest& rhs) noexcept;

}  // namespace zrtp

#endif  // ZRTP_HANDSHAKE_HPP
