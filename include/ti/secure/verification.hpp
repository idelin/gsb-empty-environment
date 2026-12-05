#pragma once

#include "ti/secure/byte_view.hpp"
#include "ti/secure/certificate.hpp"
#include "ti/secure/error.hpp"
#include "ti/secure/firmware.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace ti::secure {

struct EFuseState {
    Sha512Digest smpk{};
    Sha512Digest bmpk{};
    std::uint32_t keycnt = 0;  // 1: SMPK only, 2: SMPK revoked, BMPK only
    std::array<std::uint32_t, 3> swrev{};
    std::vector<std::uint8_t> uid;
};

struct VerifyPolicy {
    EFuseState efuse;
    ImageType expected_image_type = ImageType::Sbl;
    SignatureVerifier signature_verifier;
    std::uint32_t allowed_debug_mask = kDebugAllowedMask;
};

struct VerificationResult {
    bool ok = false;
    Error error;
    bool debug_authorized = false;
    std::uint32_t debug_level = 0;
    std::uint32_t certificate_swrev = 0;
    ImageType image_type = ImageType::Sbl;
};

VerificationResult verify_boot_image(ByteView image, const VerifyPolicy& policy);

VerificationResult verify_certificate_and_payload(
    ByteView certificate_der,
    ByteView payload,
    const VerifyPolicy& policy);

}  // namespace ti::secure
