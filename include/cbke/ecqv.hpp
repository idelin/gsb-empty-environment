#pragma once

#include "cbke/p256.hpp"

#include <map>
#include <set>
#include <vector>

namespace cbke::ecqv {

/// Binary ECQV (Certicom SEC 4 / Zigbee CBKE profile) certificate layout,
/// all multi-byte integers big-endian:
///
/// offset  size  field
/// 0       1     format version (0x01)
/// 1       1     certificate type (0x00 = ECQV implicit)
/// 2       1     curve identifier (0x0D = NIST P-256)
/// 3       1     hash identifier (0x02 = SHA-256)
/// 4       8     serial number
/// 12      8     issuer EUI-64 (CA)
/// 20      8     subject EUI-64 (device)
/// 28      4     valid-from (unix seconds)
/// 32      4     valid duration (seconds, 0 = not enforced)
/// 36      1     key usage flags
/// 37      33    compressed reconstruction public key P_U (02/03 + X)
/// 70      2     extensions length L (big-endian)
/// 72      L     extension TLVs: u8 tag | u16 length | value
constexpr std::uint8_t CERT_FORMAT_VERSION = 0x01;
constexpr std::uint8_t CERT_TYPE_ECQV_IMPLICIT = 0x00;
constexpr std::uint8_t KEY_USAGE_CBKE = 0x01;
constexpr std::uint16_t CBKE_SUITE_P256_SHA256 = p256::CBKE_SUITE_P256_SHA256;

constexpr std::uint8_t EXT_PROFILE_ATTRIBUTES = 0x01;
constexpr std::uint8_t EXT_CBKE_SUITE = 0x02;
constexpr std::uint8_t EXT_DEVICE_CAPABILITIES = 0x03;

constexpr std::size_t SERIAL_BYTES = EUI64_BYTES;
constexpr std::size_t EUI_BYTES = EUI64_BYTES;
constexpr std::size_t FIXED_HEADER_BYTES = 72;

struct Extension {
    std::uint8_t tag = 0;
    Bytes value;
};

struct EcqvCertificate {
    std::uint8_t format_version = CERT_FORMAT_VERSION;
    std::uint8_t cert_type = CERT_TYPE_ECQV_IMPLICIT;
    std::uint8_t curve_id = p256::CURVE_ID_P256;
    std::uint8_t hash_id = p256::HASH_ID_SHA256;
    Bytes serial;
    Eui64 issuer_eui{};
    Eui64 subject_eui{};
    std::uint32_t valid_from = 0;
    std::uint32_t valid_duration = 0;
    std::uint8_t key_usage = KEY_USAGE_CBKE;
    p256::AffinePoint reconstruction_point; // P_U
    std::vector<Extension> extensions;
    Bytes encoded;                          // exact canonical wire bytes
};

Result<EcqvCertificate> parse_certificate(const Bytes& wire);
Result<EcqvCertificate> parse_certificate(const std::uint8_t* data, std::size_t length);
Result<Bytes> encode_certificate(const EcqvCertificate& certificate);

const Bytes* find_extension(const EcqvCertificate& certificate, std::uint8_t tag);

/// Trust anchors map an issuer EUI-64 to the CA static public key Q_CA.
class TrustStore {
public:
    Status add_anchor(const Eui64& issuer_eui, const p256::AffinePoint& ca_public);
    Status add_anchor_wire(const Eui64& issuer_eui, const Bytes& uncompressed_point);

    bool contains(const Eui64& issuer_eui) const;
    const p256::AffinePoint* find(const Eui64& issuer_eui) const;
    std::size_t size() const { return anchors_.size(); }

private:
    std::map<Eui64, p256::AffinePoint> anchors_;
};

/// Revocation list keyed by certificate serial number and/or subject EUI-64.
class RevocationList {
public:
    void revoke_serial(const Bytes& serial8);
    void revoke_subject(const Eui64& subject_eui);
    bool is_revoked(const EcqvCertificate& certificate) const;

private:
    std::set<Bytes> revoked_serials_;
    std::set<Eui64> revoked_subjects_;
};

struct VerifyOptions {
    std::uint32_t now_seconds = 0; // 0 disables the validity window check
    bool enforce_validity = false;
};

struct VerifiedCertificate {
    EcqvCertificate certificate;
    p256::AffinePoint subject_public; // Q_U = e*P_U + Q_CA
    Bytes reconstruction_hash;        // e = SHA-256(encoded certificate)
};

Result<VerifiedCertificate> verify_certificate(const Bytes& wire,
                                               const TrustStore& trust,
                                               const RevocationList* revocation,
                                               const VerifyOptions& options = {});

Result<VerifiedCertificate> verify_certificate(const EcqvCertificate& certificate,
                                               const TrustStore& trust,
                                               const RevocationList* revocation,
                                               const VerifyOptions& options = {});

/// Reconstructs Q_U = e*P_U + Q_CA with e = SHA-256(encoded certificate)
/// reduced modulo n, and verifies the result is a non-infinity curve point.
Result<p256::AffinePoint> reconstruct_public_key(const EcqvCertificate& certificate,
                                                 const p256::AffinePoint& ca_public,
                                                 Bytes* hash_out = nullptr);

/// Issuer-side helper used by tests, demos and host CA simulators. Given the
/// CA private scalar d_CA and reconstruction nonce k (P_U = k*G), it emits
/// the encoded certificate and the subject private share d_U satisfying
/// d_U*G = Q_U = e*P_U + Q_CA, i.e. d_U = e*k + d_CA (mod n).
struct IssuedCertificate {
    EcqvCertificate certificate;
    Bytes wire;
    p256::Scalar subject_private;
    p256::AffinePoint subject_public;
};

IssuedCertificate issue_certificate(
    const Eui64& issuer_eui,
    const p256::Scalar& ca_private,
    const Eui64& subject_eui,
    const Bytes& serial8,
    const p256::Scalar& reconstruction_nonce,
    const std::vector<Extension>& extensions = {},
    std::uint32_t valid_from = 0,
    std::uint32_t valid_duration = 0,
    std::uint8_t key_usage = KEY_USAGE_CBKE);

} // namespace cbke::ecqv
