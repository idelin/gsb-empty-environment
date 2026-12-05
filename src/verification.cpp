#include "ti/secure/verification.hpp"

#include <exception>
#include <utility>

namespace ti::secure {
namespace {

VerificationResult failure(ErrorCode code, const char* message, std::size_t offset = 0) {
    VerificationResult result;
    result.ok = false;
    result.error = make_error(code, message, offset);
    return result;
}

}  // namespace

VerificationResult verify_certificate_and_payload(
    ByteView certificate_der,
    ByteView payload,
    const VerifyPolicy& policy) {
    Result<Certificate> parsed = parse_certificate(certificate_der);
    if (!parsed) {
        VerificationResult result;
        result.error = parsed.error();
        return result;
    }

    const Certificate& certificate = parsed.value();
    VerificationResult result;
    result.image_type = certificate.boot_info.image_type;
    result.certificate_swrev = certificate.software_revision;

    if (!certificate.has_boot_info()) {
        return failure(ErrorCode::CertificateExtensionMissing,
                       "Boot Info extension is missing");
    }
    if (!certificate.has_image_integrity()) {
        return failure(ErrorCode::CertificateExtensionMissing,
                       "Image Integrity extension is missing");
    }
    if (!certificate.has_software_revision()) {
        return failure(ErrorCode::CertificateExtensionMissing,
                       "Software Revision extension is missing");
    }
    if (certificate.boot_info.image_type != policy.expected_image_type) {
        return failure(ErrorCode::ImageTypeMismatch,
                       "certificate image type does not match expected image type");
    }

    if (policy.efuse.keycnt != 1 && policy.efuse.keycnt != 2) {
        return failure(ErrorCode::KeyCountInvalid,
                       "eFuse KEYCNT must be 1 or 2");
    }

    const bool matches_smpk =
        constant_time_equal(ByteView(certificate.public_key_hash),
                            ByteView(policy.efuse.smpk));
    const bool matches_bmpk =
        constant_time_equal(ByteView(certificate.public_key_hash),
                            ByteView(policy.efuse.bmpk));
    if (policy.efuse.keycnt == 2 && matches_smpk) {
        return failure(ErrorCode::RootKeyRevoked,
                       "SMPK is revoked by KEYCNT=2");
    }
    const bool active_key_matches =
        policy.efuse.keycnt == 1 ? matches_smpk : matches_bmpk;
    if (!active_key_matches) {
        return failure(ErrorCode::RootKeyHashMismatch,
                       "certificate public key hash does not match active root key");
    }

    if (!policy.signature_verifier) {
        return failure(ErrorCode::SignatureRejected,
                       "no signature verifier callback was supplied");
    }
    bool signature_ok = false;
    try {
        SignatureVerificationInput input;
        input.subject_public_key_info = certificate.subject_public_key_info();
        input.tbs_certificate = certificate.tbs_certificate();
        input.signature = certificate.signature();
        input.signature_unused_bits = certificate.signature_unused_bits;
        input.signature_algorithm_oid = certificate.signature_algorithm_oid;
        signature_ok = policy.signature_verifier(input);
    } catch (...) {
        return failure(ErrorCode::SignatureRejected,
                       "signature verifier callback threw an exception");
    }
    if (!signature_ok) {
        return failure(ErrorCode::SignatureRejected,
                       "certificate signature was rejected by callback");
    }

    if (certificate.image_integrity.image_length !=
        static_cast<std::uint64_t>(payload.size())) {
        return failure(ErrorCode::ImageLengthMismatch,
                       "payload length does not match Image Integrity declaration");
    }
    const Sha512Digest actual_digest = sha512(payload);
    if (!constant_time_equal(ByteView(actual_digest),
                             ByteView(certificate.image_integrity.digest))) {
        return failure(ErrorCode::ImageDigestMismatch,
                       "payload SHA-512 does not match Image Integrity declaration");
    }

    if (certificate.software_revision <
        policy.efuse.swrev[static_cast<std::size_t>(certificate.boot_info.image_type)]) {
        return failure(ErrorCode::SoftwareRevisionRollback,
                       "certificate software revision is below eFuse SWREV");
    }

    if (certificate.has_debug_extension()) {
        const std::uint32_t effective_allowed_mask =
            policy.allowed_debug_mask & kDebugAllowedMask;
        if ((certificate.debug_extension.level & ~effective_allowed_mask) != 0) {
            return failure(ErrorCode::DebugMaskInvalid,
                           "debug level contains unsupported permission bits");
        }
        if (!constant_time_equal(ByteView(certificate.debug_extension.uid),
                                 ByteView(policy.efuse.uid))) {
            return failure(ErrorCode::DebugUidMismatch,
                           "debug UID does not match the device eFuse UID");
        }
        result.debug_authorized = certificate.debug_extension.level != 0;
        result.debug_level = certificate.debug_extension.level;
    }

    result.ok = true;
    result.error = {};
    return result;
}

VerificationResult verify_boot_image(ByteView image, const VerifyPolicy& policy) {
    Result<FirmwareView> firmware = extract_firmware(image);
    if (!firmware) {
        VerificationResult result;
        result.error = firmware.error();
        return result;
    }
    return verify_certificate_and_payload(
        firmware.value().certificate,
        firmware.value().payload,
        policy);
}

}  // namespace ti::secure
