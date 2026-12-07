#pragma once

#include "nfcsec/crypto.hpp"
#include "nfcsec/pdu.hpp"

#include <cstdint>
#include <functional>

namespace nfcsec {

// Which endpoint of the NFC-SEC exchange this instance represents. The
// initiator sends ACT_REQ first (ECMA-385 test rules).
enum class Role : std::uint8_t {
    Initiator = 0,
    Responder = 1
};

// Strict protocol machine states. The happy path is
// Created -> ActReqSent/ActResSent -> VfyReqSent/Established -> Terminated,
// i.e. ACT -> VFY -> ENC -> TER with no jumps.
enum class SessionState : std::uint8_t {
    Created = 0,
    ActReqSent,   // Initiator: ACT_REQ on the wire, waiting for ACT_RES
    ActResSent,   // Responder: ACT_RES sent, waiting for VFY_REQ
    VfyReqSent,   // Initiator: VFY_REQ sent, waiting for VFY_RES
    Established,  // Mutual key confirmation finished; ENC/TER allowed
    Terminated,   // TER sent or received
    Failed        // Handshake/policy violation; terminal
};

const char* session_state_name(SessionState state) noexcept;

// ---------------------------------------------------------------------------
// Key exchange injection.
//
// The library deliberately does not bundle an ECDH implementation: NFC-SEC
// deployments commonly use platform secure elements, HSMs or hardware
// NFC controllers for ECDH. The caller supplies two callbacks:
//   * generate_local_public() returns this endpoint's ephemeral public blob
//     (the same opaque bytes are carried in ACT_REQ/ACT_RES);
//   * compute_shared_secret(peer_public) runs the ECDH (or any agreed KEX)
//     and returns the shared secret used as HKDF input key material.
// A stateful IKeyExchange implementation can be adapted with
// kex_callbacks().
// ---------------------------------------------------------------------------
using KexPublicFn = std::function<Bytes()>;
using KexSharedFn = std::function<Bytes(const Bytes& peer_public)>;

struct KexCallbacks {
    KexPublicFn generate_local_public;
    KexSharedFn compute_shared_secret;
};

class IKeyExchange {
public:
    virtual ~IKeyExchange() = default;

    // Ephemeral public key blob for this session (generated per activation).
    virtual Bytes local_public() = 0;

    // Shared secret from the peer's ephemeral public key blob.
    virtual Bytes shared_secret(const Bytes& peer_public) = 0;
};

// Adapts a stateful IKeyExchange to the callback struct. The returned
// callbacks hold a raw reference to `kex`; keep the object alive for the
// lifetime of the SecureChannel.
KexCallbacks kex_callbacks(IKeyExchange& kex);

// Returns `length` cryptographically strong random bytes.
using RandomFn = std::function<Bytes(std::size_t length)>;

struct SessionConfig {
    Role role = Role::Initiator;
    KexCallbacks kex;

    // Optional deterministic/injected random source (tests, deterministic
    // builds, hardware RNG). When empty, the platform CSPRNG is used.
    RandomFn random;

    // Protocol identifier to negotiate. This build implements the hardened
    // NFC-SEC-01 profile (PID 0x01): ECDH via callback, HKDF-SHA-256 key
    // schedule, AES-128-GCM data plane and HMAC-SHA-256 confirmation.
    std::uint8_t pid = PID_NFC_SEC_01;

    // Sequence counters are normally zero. These seams allow embedders to
    // resume a channel and the test suite to exercise 32-bit wrap handling
    // without sending 2^32 frames.
    std::uint32_t initial_send_sequence = 0;
    std::uint32_t initial_recv_sequence = 0;
};

// Derived key material. Direction-isolated traffic keys mean frames reflected
// into the wrong direction fail GCM verification even if headers are copied.
struct SessionKeys {
    Bytes master_prk;                  // HKDF-Extract output (master secret)
    Bytes key_initiator_to_responder;  // K_IR: AES-128 key for I->R ENC
    Bytes key_responder_to_initiator;  // K_RI: AES-128 key for R->I ENC
    Bytes vfy_key_initiator;           // HMAC key for the initiator VFY tag
    Bytes vfy_key_responder;           // HMAC key for the responder VFY tag
};

// Result of the unified receive entry point.
struct ReceivedMessage {
    SepMessage type = SepMessage::Error;
    Bytes reply;         // PDU that must be transmitted back (empty if none)
    Bytes plaintext;     // Decrypted payload for ENC
    std::uint8_t term_reason = TER_REASON_NORMAL;  // For TER
};

// Strict NFC-SEC SCH secure channel for one activation. Instances are not
// thread-safe; external synchronization is required if shared across threads.
class SecureChannel {
public:
    explicit SecureChannel(SessionConfig config);

    SessionState state() const noexcept { return state_; }
    Role role() const noexcept { return config_.role; }
    std::uint8_t pid() const noexcept { return config_.pid; }
    std::uint32_t next_send_sequence() const;
    std::uint32_t next_recv_sequence() const;
    std::uint8_t termination_reason() const noexcept { return term_reason_; }

    const Bytes& initiator_challenge() const noexcept { return challenge_i_; }
    const Bytes& responder_challenge() const noexcept { return challenge_r_; }
    const Bytes& initiator_public() const noexcept { return public_i_; }
    const Bytes& responder_public() const noexcept { return public_r_; }
    const Bytes& transcript() const noexcept { return transcript_; }
    const SessionKeys& keys() const noexcept { return keys_; }

    // ---- Handshake drivers ------------------------------------------------
    // Initiator: build and return ACT_REQ (Created -> ActReqSent).
    Bytes start_activation();

    // Responder: consume ACT_REQ and return ACT_RES (Created -> ActResSent).
    Bytes handle_act_request(const Bytes& pdu);

    // Initiator: consume ACT_RES, derive keys and return VFY_REQ
    // (ActReqSent -> VfyReqSent).
    Bytes handle_act_response(const Bytes& pdu);

    // Responder: verify VFY_REQ and return VFY_RES (ActResSent -> Established).
    Bytes handle_vfy_request(const Bytes& pdu);

    // Initiator: verify VFY_RES (VfyReqSent -> Established).
    void handle_vfy_response(const Bytes& pdu);

    // Unified transport entry: decodes, enforces the state machine and returns
    // any reply PDU / decrypted ENC plaintext / TER reason. Throws
    // NfcSecError with a stable ErrorCode on every protocol violation.
    ReceivedMessage receive(const Bytes& pdu);

    // ---- Data plane ------------------------------------------------------
    // Encrypt and frame one application payload as an ENC PDU. Requires
    // Established; monotonically consumes the send sequence number.
    Bytes seal(const Bytes& plaintext);

    // Validate and decrypt an ENC PDU, enforcing strict in-order 32-bit sequence
    // numbers and the 16-byte GCM tag.
    Bytes open(const Bytes& pdu);

    // ---- Termination -----------------------------------------------------
    // Emit a TER PDU and move to Terminated (Established -> Terminated).
    Bytes terminate(std::uint8_t reason = TER_REASON_NORMAL);

private:
    // Decodes a wire PDU and enforces service/PID policy. Policy violations
    // move the machine to Failed before throwing.
    Frame decode_and_check(const Bytes& pdu);
    void check_policy(const Frame& frame);
    Bytes random_challenge();
    Bytes invoke_local_public();
    Bytes invoke_shared_secret(const Bytes& peer_public);
    void derive_keys(const Bytes& ecdh_shared_secret);
    Bytes confirmation_tag(const Bytes& mac_key,
                           const Bytes& transcript_prefix, Role tagger,
                           SepMessage message) const;
    Bytes make_enc_frame(std::uint32_t sequence, Direction direction,
                         const Bytes& key, const Bytes& plaintext) const;
    void mark_failed() noexcept { state_ = SessionState::Failed; }

    SessionConfig config_;
    RandomFn rng_;
    SessionState state_ = SessionState::Created;

    Bytes challenge_i_;  // 16-byte initiator challenge
    Bytes challenge_r_;  // 16-byte responder challenge
    Bytes public_i_;     // Initiator ephemeral public blob
    Bytes public_r_;     // Responder ephemeral public blob

    SessionKeys keys_;
    Bytes transcript_;  // Concatenation of handshake wire PDUs

    std::uint64_t send_counter_ = 0;
    std::uint64_t recv_next_ = 0;
    std::uint8_t term_reason_ = TER_REASON_NORMAL;
};

}  // namespace nfcsec
