#include "cbke/ecmqv.hpp"

#include "cbke/hmac_sha256.hpp"
#include "cbke/sha256.hpp"

#include <cstring>

namespace cbke::ecmqv {

const char* const DOMAIN_LABEL = "CBKE-ECMQV-P256-SHA256-v1";
const char* const MAC_LABEL_U = "CBKE-Confirm-MacU-v1";
const char* const MAC_LABEL_V = "CBKE-Confirm-MacV-v1";

Bytes direction_label(Direction direction) {
    return bytes_from_string(direction == Direction::InitiatorToResponder
                                 ? MAC_LABEL_U
                                 : MAC_LABEL_V);
}

Bytes build_transcript(const Transcript& transcript) {
    Bytes out;
    Bytes domain = bytes_from_string(DOMAIN_LABEL);
    append_be16(out, static_cast<std::uint16_t>(domain.size()));
    append_bytes(out, domain.data(), domain.size());

    append_bytes(out, transcript.initiator_eui.data(), EUI64_BYTES);
    append_bytes(out, transcript.responder_eui.data(), EUI64_BYTES);

    Bytes ephemeral_initiator =
        p256::encode_uncompressed(transcript.ephemeral_initiator);
    Bytes ephemeral_responder =
        p256::encode_uncompressed(transcript.ephemeral_responder);
    append_bytes(out, ephemeral_initiator.data(), ephemeral_initiator.size());
    append_bytes(out, ephemeral_responder.data(), ephemeral_responder.size());

    Bytes cert_initiator_hash = sha256(transcript.certificate_initiator);
    Bytes cert_responder_hash = sha256(transcript.certificate_responder);
    append_bytes(out, cert_initiator_hash.data(), cert_initiator_hash.size());
    append_bytes(out, cert_responder_hash.data(), cert_responder_hash.size());
    return out;
}

Bytes compute_confirmation_mac(const Bytes& mac_key, const Bytes& transcript,
                              Direction direction) {
    Bytes message = concat_bytes(transcript, direction_label(direction));
    return hmac_sha256(mac_key, message);
}

bool verify_confirmation_mac(const Bytes& mac_key, const Bytes& transcript,
                             Direction direction, const Bytes& tag) {
    if (tag.size() != CONFIRM_MAC_BYTES) {
        return false;
    }
    Bytes expected = compute_confirmation_mac(mac_key, transcript, direction);
    return ct_equal(expected, tag);
}

Result<KeyMaterial> derive_keys(const Bytes& shared_secret,
                               const Bytes& transcript) {
    if (shared_secret.size() != Z_BYTES) {
        return Error::InvalidEncoding;
    }

    Bytes salt = sha256(concat_bytes(bytes_from_string(DOMAIN_LABEL),
                                     bytes_from_string(":KDF-SALT")));
    Bytes prk = hmac_sha256(salt, shared_secret);

    // HKDF-Expand with L = 48: T(1) = HMAC(PRK, info || 0x01),
    // T(2) = HMAC(PRK, T(1) || info || 0x02).
    Bytes info_with_counter1 = concat_bytes(transcript, Bytes{0x01});
    Bytes t1 = hmac_sha256(prk, info_with_counter1);

    Bytes t2_message;
    t2_message.reserve(t1.size() + transcript.size() + 1);
    t2_message.insert(t2_message.end(), t1.begin(), t1.end());
    t2_message.insert(t2_message.end(), transcript.begin(), transcript.end());
    t2_message.push_back(0x02);
    Bytes t2 = hmac_sha256(prk, t2_message);

    KeyMaterial material;
    material.mac_key = t1; // 32 bytes
    material.key_data.assign(t2.begin(), t2.begin() + KEY_DATA_BYTES); // 16
    return material;
}

Result<Bytes> shared_secret(const p256::Scalar& self_ephemeral_private,
                             const p256::Scalar& self_static_private,
                             const p256::AffinePoint& self_ephemeral_public,
                             const p256::AffinePoint& peer_ephemeral_public,
                             const p256::AffinePoint& peer_static_public) {
    if (self_ephemeral_public.infinity || peer_ephemeral_public.infinity ||
        peer_static_public.infinity) {
        return Error::PointAtInfinity;
    }

    p256::Scalar w_self = p256::ecmqv_window(self_ephemeral_public);
    p256::Scalar w_peer = p256::ecmqv_window(peer_ephemeral_public);

    p256::Scalar w_self_static =
        p256::scalar_mul_mod_n(w_self, self_static_private);
    p256::Scalar u =
        p256::scalar_add_mod_n(self_ephemeral_private, w_self_static);

    p256::AffinePoint w_peer_static =
        p256::scalar_mul(peer_static_public, w_peer.be.data());
    p256::AffinePoint combined_peer =
        p256::point_add(peer_ephemeral_public, w_peer_static);
    if (combined_peer.infinity) {
        return Error::PointAtInfinity;
    }

    p256::AffinePoint agreement =
        p256::scalar_mul(combined_peer, u.be.data());
    if (agreement.infinity) {
        return Error::PointAtInfinity;
    }

    return Bytes(agreement.x.begin(), agreement.x.end());
}

} // namespace cbke::ecmqv
