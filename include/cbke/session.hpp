#pragma once

#include "cbke/ecqv.hpp"
#include "cbke/ecmqv.hpp"
#include "cbke/rng.hpp"

#include <functional>

namespace cbke {

enum class Role : std::uint8_t {
    Initiator, // sends Initiate + MacU, verifies MacV
    Responder, // receives Initiate, sends Ephemeral + MacV, verifies MacU
};

enum class CbkeState : std::uint8_t {
    Idle,
    InitiateSent,     // initiator produced step 1
    InitiateReceived, // responder validated step 1
    EphemeralSent,    // responder produced step 2 and derived keys
    ConfirmUSent,     // initiator produced MacU (step 3)
    Established,      // local party verified the peer confirmation
    Failed,
};

/// Binary payload codecs for the four modeled CBKE messages.
namespace cbke_wire {

enum class WireType : std::uint8_t {
    Initiate = 1,
    Ephemeral = 2,
    ConfirmU = 3,
    ConfirmV = 4,
};

struct FramedMessage {
    WireType type = WireType::Initiate;
    Bytes payload;
};

Bytes frame_message(WireType type, const Bytes& payload);
Result<FramedMessage> unframe_message(const Bytes& wire);

struct InitiateMessage {
    std::uint16_t suite = ecqv::CBKE_SUITE_P256_SHA256;
    Bytes certificate;                    // encoded ECQV certificate of I
    p256::AffinePoint ephemeral;          // E_I (canonical wire = 65 bytes)
};

struct EphemeralMessage {
    std::uint16_t suite = ecqv::CBKE_SUITE_P256_SHA256;
    Bytes certificate;                    // encoded ECQV certificate of R
    p256::AffinePoint ephemeral;          // E_R
};

Result<Bytes> encode_initiate(const InitiateMessage& message);
Result<InitiateMessage> decode_initiate(const Bytes& wire);

Result<Bytes> encode_ephemeral(const EphemeralMessage& message);
Result<EphemeralMessage> decode_ephemeral(const Bytes& wire);

Bytes encode_confirm(const Bytes& mac32);
Result<Bytes> decode_confirm(const Bytes& wire);

} // namespace cbke_wire

using RngFunction = std::function<void(std::uint8_t*, std::size_t)>;

struct EndpointConfig {
    Role role = Role::Initiator;
    p256::Scalar static_private; // reconstructed d_U matching own certificate Q_U
    Bytes own_certificate;       // exact encoded ECQV certificate
    const ecqv::TrustStore* trust = nullptr;
    const ecqv::RevocationList* revocation = nullptr;
    std::uint16_t suite = ecqv::CBKE_SUITE_P256_SHA256;
    std::uint32_t now_seconds = 0; // nonzero enforces certificate validity window
    RngFunction rng;               // empty => platform CSPRNG
};

/// One CBKE endpoint with an explicit four-transition state machine.
/// KeyData is only exportable after the local party has verified the peer's
/// explicit key-confirmation MAC; every out-of-order call is rejected with
/// Error::StateViolation.
class CbkeEndpoint {
public:
    CbkeEndpoint() = default;

    static Result<CbkeEndpoint> create(EndpointConfig config);

    CbkeState state() const { return state_; }
    Error last_error() const { return error_; }
    Role role() const { return config_.role; }

    const Eui64& self_eui() const { return own_certificate_.subject_eui; }
    const Eui64& peer_eui() const { return peer_eui_; }
    bool established() const { return state_ == CbkeState::Established; }

    /// Step 1 (initiator): build Initiate Key Establishment payload.
    Result<Bytes> build_initiate();
    Result<Bytes> build_initiate_with_ephemeral(const p256::Scalar& ephemeral_private);

    /// Step 1 (responder): consume Initiate Key Establishment payload.
    Status handle_initiate(const Bytes& wire);

    /// Step 2 (responder): build Ephemeral Data payload.
    Result<Bytes> build_ephemeral();
    Result<Bytes> build_ephemeral_with_ephemeral(const p256::Scalar& ephemeral_private);

    /// Step 2 (initiator): consume Ephemeral Data and return the step-3
    /// Confirm Key Data payload carrying MacU.
    Result<Bytes> handle_ephemeral(const Bytes& wire);

    /// Step 3 (responder): verify MacU and return the step-4 Confirm Key
    /// Data payload carrying MacV.
    Result<Bytes> handle_confirm_u(const Bytes& wire);

    /// Step 4 (initiator): verify MacV and complete the handshake.
    Status handle_confirm_v(const Bytes& wire);

    /// Exports MacKey + 16-byte KeyData only in Established state.
    Result<ecmqv::KeyMaterial> key_material() const;

    const Bytes& transcript() const { return transcript_; }
    const Bytes& shared_secret() const { return z_; }
    const Bytes& mac_u() const { return mac_u_; }
    const Bytes& mac_v() const { return mac_v_; }

private:
    Status fail(Error error);
    p256::Scalar generate_ephemeral_scalar() const;
    Result<Bytes> produce_initiate(const p256::Scalar& ephemeral_private);
    Result<Bytes> produce_ephemeral(const p256::Scalar& ephemeral_private);
    Status ingest_peer(const Bytes& certificate_wire,
                        const p256::AffinePoint& ephemeral,
                        bool check_reflection);
    Status derive_session_keys();

    EndpointConfig config_;
    CbkeState state_ = CbkeState::Idle;
    Error error_ = Error::Ok;

    ecqv::EcqvCertificate own_certificate_;
    p256::AffinePoint self_public_;

    p256::Scalar self_eph_private_{};
    p256::AffinePoint self_eph_public_;
    bool has_self_eph_ = false;

    Eui64 peer_eui_{};
    Bytes peer_certificate_wire_;
    p256::AffinePoint peer_public_;
    p256::AffinePoint peer_eph_public_;

    Bytes transcript_;
    Bytes z_;
    ecmqv::KeyMaterial keys_;
    Bytes mac_u_;
    Bytes mac_v_;
};

struct HandshakeConfig {
    EndpointConfig initiator;
    EndpointConfig responder;
    p256::Scalar initiator_ephemeral;
    p256::Scalar responder_ephemeral;
};

struct HandshakeOutcome {
    Bytes initiate_wire;
    Bytes ephemeral_wire;
    Bytes confirm_u_wire;
    Bytes confirm_v_wire;
    ecmqv::KeyMaterial initiator_keys;
    ecmqv::KeyMaterial responder_keys;
    Bytes initiator_mac_u;
    Bytes responder_mac_v;
};

/// Drives the complete four-message handshake in-process with explicitly
/// supplied ephemeral scalars (deterministic tests/demos).
Result<HandshakeOutcome> run_handshake(const HandshakeConfig& config);

} // namespace cbke
