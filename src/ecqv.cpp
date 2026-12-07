#include "cbke/ecqv.hpp"

#include "cbke/sha256.hpp"

#include <cstring>

namespace cbke::ecqv {

namespace {

constexpr std::size_t OFF_VERSION = 0;
constexpr std::size_t OFF_TYPE = 1;
constexpr std::size_t OFF_CURVE = 2;
constexpr std::size_t OFF_HASH = 3;
constexpr std::size_t OFF_SERIAL = 4;
constexpr std::size_t OFF_ISSUER = 12;
constexpr std::size_t OFF_SUBJECT = 20;
constexpr std::size_t OFF_VALID_FROM = 28;
constexpr std::size_t OFF_VALID_DURATION = 32;
constexpr std::size_t OFF_KEY_USAGE = 36;
constexpr std::size_t OFF_PU = 37; // 33-byte compressed point
constexpr std::size_t OFF_EXT_LEN = 70;
constexpr std::size_t OFF_EXTENSIONS = 72;

} // namespace

Result<EcqvCertificate> parse_certificate(const std::uint8_t* data, std::size_t length) {
    if (data == nullptr) {
        return Error::BadCertificate;
    }
    if (length < FIXED_HEADER_BYTES) {
        return Error::BadCertificate;
    }

    EcqvCertificate certificate;
    certificate.encoded.assign(data, data + length);

    certificate.format_version = data[OFF_VERSION];
    certificate.cert_type = data[OFF_TYPE];
    certificate.curve_id = data[OFF_CURVE];
    certificate.hash_id = data[OFF_HASH];

    if (certificate.format_version != CERT_FORMAT_VERSION ||
        certificate.cert_type != CERT_TYPE_ECQV_IMPLICIT) {
        return Error::BadCertificate;
    }
    if (certificate.curve_id != p256::CURVE_ID_P256 ||
        certificate.hash_id != p256::HASH_ID_SHA256) {
        return Error::UnsupportedSuite;
    }

    certificate.serial.assign(data + OFF_SERIAL, data + OFF_SERIAL + SERIAL_BYTES);
    std::memcpy(certificate.issuer_eui.data(), data + OFF_ISSUER, EUI_BYTES);
    std::memcpy(certificate.subject_eui.data(), data + OFF_SUBJECT, EUI_BYTES);
    certificate.valid_from = load_be32(data + OFF_VALID_FROM);
    certificate.valid_duration = load_be32(data + OFF_VALID_DURATION);
    certificate.key_usage = data[OFF_KEY_USAGE];

    Result<p256::AffinePoint> point = p256::decode_point(data + OFF_PU,
                                                         p256::COMPRESSED_POINT_BYTES);
    if (!point.ok()) {
        return point.error();
    }
    certificate.reconstruction_point = point.value();

    std::uint16_t extension_length = load_be16(data + OFF_EXT_LEN);
    if (FIXED_HEADER_BYTES + extension_length != length) {
        return Error::BadCertificate;
    }

    std::size_t position = 0;
    const std::uint8_t* extensions = data + OFF_EXTENSIONS;
    while (position < extension_length) {
        if (extension_length - position < 3) {
            return Error::BadCertificate;
        }
        std::uint8_t tag = extensions[position];
        std::uint16_t value_length = load_be16(extensions + position + 1);
        position += 3;
        if (value_length > extension_length - position) {
            return Error::BadCertificate;
        }
        Extension extension;
        extension.tag = tag;
        extension.value.assign(extensions + position,
                               extensions + position + value_length);
        certificate.extensions.push_back(std::move(extension));
        position += value_length;
    }

    return certificate;
}

Result<EcqvCertificate> parse_certificate(const Bytes& wire) {
    return parse_certificate(wire.data(), wire.size());
}

Result<Bytes> encode_certificate(const EcqvCertificate& certificate) {
    if (certificate.serial.size() != SERIAL_BYTES) {
        return Error::BadCertificate;
    }
    if (certificate.reconstruction_point.infinity) {
        return Error::BadCertificate;
    }

    Bytes extension_block;
    for (const Extension& extension : certificate.extensions) {
        if (extension.value.size() > 0xffffu) {
            return Error::BadCertificate;
        }
        append_u8(extension_block, extension.tag);
        append_be16(extension_block, static_cast<std::uint16_t>(extension.value.size()));
        append_bytes(extension_block, extension.value.data(), extension.value.size());
    }
    if (extension_block.size() > 0xffffu) {
        return Error::BadCertificate;
    }

    Bytes wire;
    wire.reserve(FIXED_HEADER_BYTES + extension_block.size());
    append_u8(wire, certificate.format_version);
    append_u8(wire, certificate.cert_type);
    append_u8(wire, certificate.curve_id);
    append_u8(wire, certificate.hash_id);
    append_bytes(wire, certificate.serial.data(), certificate.serial.size());
    append_bytes(wire, certificate.issuer_eui.data(), certificate.issuer_eui.size());
    append_bytes(wire, certificate.subject_eui.data(), certificate.subject_eui.size());
    append_be32(wire, certificate.valid_from);
    append_be32(wire, certificate.valid_duration);
    append_u8(wire, certificate.key_usage);

    Bytes compressed = p256::encode_compressed(certificate.reconstruction_point);
    if (compressed.size() != p256::COMPRESSED_POINT_BYTES) {
        return Error::BadCertificate;
    }
    append_bytes(wire, compressed.data(), compressed.size());
    append_be16(wire, static_cast<std::uint16_t>(extension_block.size()));
    append_bytes(wire, extension_block.data(), extension_block.size());

    if (wire.size() != FIXED_HEADER_BYTES + extension_block.size()) {
        return Error::BadCertificate;
    }
    return wire;
}

const Bytes* find_extension(const EcqvCertificate& certificate, std::uint8_t tag) {
    for (const Extension& extension : certificate.extensions) {
        if (extension.tag == tag) {
            return &extension.value;
        }
    }
    return nullptr;
}

Status TrustStore::add_anchor(const Eui64& issuer_eui,
                              const p256::AffinePoint& ca_public) {
    if (ca_public.infinity || !p256::is_on_curve(ca_public)) {
        return Error::PointNotOnCurve;
    }
    anchors_[issuer_eui] = ca_public;
    return Error::Ok;
}

Status TrustStore::add_anchor_wire(const Eui64& issuer_eui,
                                   const Bytes& uncompressed_point) {
    Result<p256::AffinePoint> point = p256::decode_point(uncompressed_point);
    if (!point.ok()) {
        return point.error();
    }
    return add_anchor(issuer_eui, point.value());
}

bool TrustStore::contains(const Eui64& issuer_eui) const {
    return anchors_.find(issuer_eui) != anchors_.end();
}

const p256::AffinePoint* TrustStore::find(const Eui64& issuer_eui) const {
    auto iterator = anchors_.find(issuer_eui);
    if (iterator == anchors_.end()) {
        return nullptr;
    }
    return &iterator->second;
}

void RevocationList::revoke_serial(const Bytes& serial8) {
    if (serial8.size() == SERIAL_BYTES) {
        revoked_serials_.insert(serial8);
    }
}

void RevocationList::revoke_subject(const Eui64& subject_eui) {
    revoked_subjects_.insert(subject_eui);
}

bool RevocationList::is_revoked(const EcqvCertificate& certificate) const {
    if (certificate.serial.size() == SERIAL_BYTES &&
        revoked_serials_.find(certificate.serial) != revoked_serials_.end()) {
        return true;
    }
    return revoked_subjects_.find(certificate.subject_eui) != revoked_subjects_.end();
}

Result<p256::AffinePoint> reconstruct_public_key(const EcqvCertificate& certificate,
                                                 const p256::AffinePoint& ca_public,
                                                 Bytes* hash_out) {
    if (ca_public.infinity || !p256::is_on_curve(ca_public)) {
        return Error::UntrustedIssuer;
    }

    Bytes encoded = certificate.encoded;
    if (encoded.empty()) {
        Result<Bytes> encoded_result = encode_certificate(certificate);
        if (!encoded_result.ok()) {
            return encoded_result.error();
        }
        encoded = encoded_result.value();
    }

    Bytes e = sha256(encoded);
    if (hash_out != nullptr) {
        *hash_out = e;
    }

    // Mandated ECQV reconstruction for this profile: Q_U = e*P_U + Q_CA.
    p256::AffinePoint e_times_pu =
        p256::scalar_mul(certificate.reconstruction_point, e.data());
    p256::AffinePoint qu = p256::point_add(e_times_pu, ca_public);

    if (qu.infinity || !p256::is_on_curve(qu)) {
        return Error::ReconstructionFailed;
    }
    return qu;
}

Result<VerifiedCertificate> verify_certificate(const EcqvCertificate& certificate,
                                               const TrustStore& trust,
                                               const RevocationList* revocation,
                                               const VerifyOptions& options) {
    const p256::AffinePoint* ca_public = trust.find(certificate.issuer_eui);
    if (ca_public == nullptr) {
        return Error::UntrustedIssuer;
    }

    if (revocation != nullptr && revocation->is_revoked(certificate)) {
        return Error::CertificateRevoked;
    }

    if (options.enforce_validity && options.now_seconds != 0) {
        std::uint64_t now = options.now_seconds;
        std::uint64_t from = certificate.valid_from;
        if (now < from) {
            return Error::CertificateExpired;
        }
        if (certificate.valid_duration != 0 &&
            now > from + static_cast<std::uint64_t>(certificate.valid_duration)) {
            return Error::CertificateExpired;
        }
    }

    Result<p256::AffinePoint> qu =
        reconstruct_public_key(certificate, *ca_public);
    if (!qu.ok()) {
        return qu.error();
    }

    VerifiedCertificate verified;
    verified.certificate = certificate;
    verified.subject_public = qu.value();
    verified.reconstruction_hash = sha256(certificate.encoded.empty()
                                              ? Bytes{}
                                              : certificate.encoded);
    return verified;
}

Result<VerifiedCertificate> verify_certificate(const Bytes& wire,
                                               const TrustStore& trust,
                                               const RevocationList* revocation,
                                               const VerifyOptions& options) {
    Result<EcqvCertificate> parsed = parse_certificate(wire);
    if (!parsed.ok()) {
        return parsed.error();
    }
    return verify_certificate(parsed.value(), trust, revocation, options);
}

IssuedCertificate issue_certificate(const Eui64& issuer_eui,
                                    const p256::Scalar& ca_private,
                                    const Eui64& subject_eui,
                                    const Bytes& serial8,
                                    const p256::Scalar& reconstruction_nonce,
                                    const std::vector<Extension>& extensions,
                                    std::uint32_t valid_from,
                                    std::uint32_t valid_duration,
                                    std::uint8_t key_usage) {
    EcqvCertificate certificate;
    certificate.serial = serial8;
    certificate.issuer_eui = issuer_eui;
    certificate.subject_eui = subject_eui;
    certificate.valid_from = valid_from;
    certificate.valid_duration = valid_duration;
    certificate.key_usage = key_usage;
    certificate.extensions = extensions;
    certificate.reconstruction_point =
        p256::scalar_mul(p256::generator(), reconstruction_nonce.be.data());

    Bytes wire = encode_certificate(certificate).value();
    certificate.encoded = wire;

    p256::AffinePoint ca_public =
        p256::scalar_mul(p256::generator(), ca_private.be.data());
    p256::AffinePoint subject_public =
        reconstruct_public_key(certificate, ca_public).value();

    p256::Scalar e = p256::scalar_from_bytes(sha256(wire));
    p256::Scalar e_times_k = p256::scalar_mul_mod_n(e, reconstruction_nonce);
    p256::Scalar subject_private =
        p256::scalar_add_mod_n(e_times_k, ca_private);

    return IssuedCertificate{std::move(certificate), std::move(wire),
                             subject_private, subject_public};
}

} // namespace cbke::ecqv
