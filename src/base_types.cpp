#include "cv2x/1609dot2.hpp"

#include <algorithm>

namespace cv2x {

const char* errorCodeName(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::Ok: return "Ok";
    case ErrorCode::Truncated: return "Truncated";
    case ErrorCode::NonMinimalLength: return "NonMinimalLength";
    case ErrorCode::LengthOutOfRange: return "LengthOutOfRange";
    case ErrorCode::NonMinimalInteger: return "NonMinimalInteger";
    case ErrorCode::IntegerOutOfRange: return "IntegerOutOfRange";
    case ErrorCode::InvalidBoolean: return "InvalidBoolean";
    case ErrorCode::InvalidChoice: return "InvalidChoice";
    case ErrorCode::InvalidEnumeration: return "InvalidEnumeration";
    case ErrorCode::InvalidValue: return "InvalidValue";
    case ErrorCode::TrailingData: return "TrailingData";
    case ErrorCode::BadVersion: return "BadVersion";
    case ErrorCode::BadCertificateType: return "BadCertificateType";
    case ErrorCode::MissingSignature: return "MissingSignature";
    case ErrorCode::UnexpectedSignature: return "UnexpectedSignature";
    case ErrorCode::MissingMandatoryField: return "MissingMandatoryField";
    case ErrorCode::OpenTypeBoundaryViolation: return "OpenTypeBoundaryViolation";
    case ErrorCode::UnsupportedFeature: return "UnsupportedFeature";
    case ErrorCode::NonCanonicalEncoding: return "NonCanonicalEncoding";
    case ErrorCode::UnknownSignerCertificate: return "UnknownSignerCertificate";
    case ErrorCode::UntrustedRoot: return "UntrustedRoot";
    case ErrorCode::BrokenChain: return "BrokenChain";
    case ErrorCode::ChainCycle: return "ChainCycle";
    case ErrorCode::ChainTooLong: return "ChainTooLong";
    case ErrorCode::InvalidSignature: return "InvalidSignature";
    case ErrorCode::HashAlgorithmUnsupported: return "HashAlgorithmUnsupported";
    case ErrorCode::CryptoUnavailable: return "CryptoUnavailable";
    case ErrorCode::ImplicitReconstructionFailed: return "ImplicitReconstructionFailed";
    case ErrorCode::CertificateRevoked: return "CertificateRevoked";
    case ErrorCode::CertificateExpired: return "CertificateExpired";
    case ErrorCode::CertificateNotYetValid: return "CertificateNotYetValid";
    case ErrorCode::MessageTimeMissing: return "MessageTimeMissing";
    case ErrorCode::MessageTimeOutOfRange: return "MessageTimeOutOfRange";
    case ErrorCode::MessageLocationMissing: return "MessageLocationMissing";
    case ErrorCode::MessageLocationOutOfRange: return "MessageLocationOutOfRange";
    case ErrorCode::RegionNotContained: return "RegionNotContained";
    case ErrorCode::PermissionNotGranted: return "PermissionNotGranted";
    case ErrorCode::SspNotGranted: return "SspNotGranted";
    case ErrorCode::IssuanceNotPermitted: return "IssuanceNotPermitted";
    case ErrorCode::ChainLengthNotPermitted: return "ChainLengthNotPermitted";
    case ErrorCode::ValidityNotContained: return "ValidityNotContained";
    }
    return "Unknown";
}

std::uint64_t Duration::microseconds() const noexcept {
    const std::uint64_t v = value;
    switch (unit) {
    case Unit::Microseconds: return v;
    case Unit::Milliseconds: return v * 1000ULL;
    case Unit::Seconds: return v * 1000000ULL;
    case Unit::Minutes: return v * 60ULL * 1000000ULL;
    case Unit::Hours: return v * 3600ULL * 1000000ULL;
    case Unit::SixtyHours: return v * 216000ULL * 1000000ULL;
    case Unit::Years: return v * 31556952ULL * 1000000ULL;
    }
    return 0;
}

std::uint64_t ValidityPeriod::startMicroseconds() const noexcept {
    return static_cast<std::uint64_t>(start) * 1000000ULL;
}

std::uint64_t ValidityPeriod::endMicroseconds() const noexcept {
    return startMicroseconds() + duration.microseconds();
}

bool sspBitmapContains(const Bytes& allowed, const Bytes& claimed) noexcept {
    if (claimed.empty()) {
        return true;
    }
    if (claimed.size() > 32 || allowed.size() > 32) {
        return false;
    }

    const std::size_t maxBytes = std::max(allowed.size(), claimed.size());
    for (std::size_t i = 0; i < maxBytes; ++i) {
        const std::uint8_t c = i < claimed.size() ? claimed[i] : 0;
        const std::uint8_t a = i < allowed.size() ? allowed[i] : 0;
        if (static_cast<std::uint8_t>(c & static_cast<std::uint8_t>(~a)) != 0) {
            return false;
        }
    }
    return true;
}

bool sspAuthorizesMessage(
    const PsidSsp& entry,
    const std::optional<ServiceSpecificPermissions>& claim) {
    if (!claim.has_value()) {
        // No SSP is claimed, so only the PSID match is required.  The default
        // permissions associated with the PSID apply.
        return true;
    }
    if (!entry.ssp.has_value()) {
        // A concrete SSP claim is never authorized by an omitted/default SSP
        // entry: the library requires explicit authorization.
        return false;
    }
    const auto& granted = *entry.ssp;
    const auto& claimed = *claim;

    if (claimed.kind == ServiceSpecificPermissions::Kind::Bitmap) {
        return granted.kind == ServiceSpecificPermissions::Kind::Bitmap &&
               sspBitmapContains(granted.bitmap, claimed.bitmap);
    }

    return granted.kind == ServiceSpecificPermissions::Kind::Opaque &&
           granted.opaqueValue == claimed.opaqueValue;
}

} // namespace cv2x
