#pragma once

#include "cbke/p256.hpp"

namespace cbke::ecmqv {

constexpr std::size_t Z_BYTES = 32;
constexpr std::size_t MAC_KEY_BYTES = 32;
constexpr std::size_t KEY_DATA_BYTES = 16;
constexpr std::size_t CONFIRM_MAC_BYTES = 32;

/// Domain-separation labels bound into the KDF and confirmation tags.
extern const char* const DOMAIN_LABEL;
extern const char* const MAC_LABEL_U; // Initiator -> Responder (MacU)
extern const char* const MAC_LABEL_V; // Responder -> Initiator (MacV)

/// Canonical handshake transcript authenticated/derived over. It binds the
/// two EUI-64 identities, both ephemeral public keys (canonical 65-byte
/// SEC1 encoding) and SHA-256 of both encoded ECQV certificates.
struct Transcript {
    Eui64 initiator_eui{};
    Eui64 responder_eui{};
    p256::AffinePoint ephemeral_initiator;
    p256::AffinePoint ephemeral_responder;
    Bytes certificate_initiator;
    Bytes certificate_responder;
};

Bytes build_transcript(const Transcript& transcript);

enum class Direction : std::uint8_t {
    InitiatorToResponder = 0, // MacU
    ResponderToInitiator = 1, // MacV
};

Bytes direction_label(Direction direction);

/// Mac = HMAC-SHA-256(MacKey, transcript || direction label).
Bytes compute_confirmation_mac(const Bytes& mac_key, const Bytes& transcript,
                               Direction direction);

/// Constant-time confirmation tag verification.
bool verify_confirmation_mac(const Bytes& mac_key, const Bytes& transcript,
                             Direction direction, const Bytes& tag);

/// Derived key material: 32-byte MacKey for key confirmation and 16-byte
/// KeyData used as the Zigbee session link key. HKDF-SHA-256 (RFC 5869)
/// with the transcript as info binds both keys to the full handshake.
struct KeyMaterial {
    Bytes mac_key;
    Bytes key_data;
};

Result<KeyMaterial> derive_keys(const Bytes& shared_secret,
                                const Bytes& transcript);

/// ECMQV shared secret Z (the 32-byte X coordinate of the agreement point).
///
/// w(P) = 2^128 + (x(P) mod 2^128);
/// self computes u = e_self + w(E_self)*d_self (mod n) and
/// Z = x( u * (E_peer + w(E_peer)*Q_peer) ).
/// Both roles call this with their own private data and obtain the same Z.
Result<Bytes> shared_secret(const p256::Scalar& self_ephemeral_private,
                            const p256::Scalar& self_static_private,
                            const p256::AffinePoint& self_ephemeral_public,
                            const p256::AffinePoint& peer_ephemeral_public,
                            const p256::AffinePoint& peer_static_public);

} // namespace cbke::ecmqv
