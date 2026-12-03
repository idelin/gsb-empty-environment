#ifndef CV2X_COMMON_HPP
#define CV2X_COMMON_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace cv2x {

using Bytes = std::vector<std::uint8_t>;

// Diagnostic codes are intentionally small and stable so embedding hosts can
// map them onto their own error-reporting / logging facilities.
enum class ErrorCode {
    Ok = 0,

    // OER / structural failures
    Truncated,
    NonMinimalLength,
    LengthOutOfRange,
    NonMinimalInteger,
    IntegerOutOfRange,
    InvalidBoolean,
    InvalidChoice,
    InvalidEnumeration,
    InvalidValue,
    TrailingData,
    BadVersion,
    BadCertificateType,
    MissingSignature,
    UnexpectedSignature,
    MissingMandatoryField,
    OpenTypeBoundaryViolation,
    UnsupportedFeature,
    NonCanonicalEncoding,

    // Trust and signature failures
    UnknownSignerCertificate,
    UntrustedRoot,
    BrokenChain,
    ChainCycle,
    ChainTooLong,
    InvalidSignature,
    HashAlgorithmUnsupported,
    CryptoUnavailable,
    ImplicitReconstructionFailed,
    CertificateRevoked,

    // Certificate / message policy failures
    CertificateExpired,
    CertificateNotYetValid,
    MessageTimeMissing,
    MessageTimeOutOfRange,
    MessageLocationMissing,
    MessageLocationOutOfRange,
    RegionNotContained,
    PermissionNotGranted,
    SspNotGranted,
    IssuanceNotPermitted,
    ChainLengthNotPermitted,
    ValidityNotContained,
};

struct Diagnostic {
    ErrorCode code = ErrorCode::Ok;
    std::size_t offset = 0;
    std::string message;

    bool ok() const noexcept { return code == ErrorCode::Ok; }
};

template <typename T>
struct Result {
    std::optional<T> value;
    Diagnostic error;

    bool ok() const noexcept { return value.has_value() && error.ok(); }
    explicit operator bool() const noexcept { return ok(); }
};

const char* errorCodeName(ErrorCode code) noexcept;

struct HashedId3 {
    std::array<std::uint8_t, 3> bytes{};

    bool operator==(const HashedId3& other) const noexcept { return bytes == other.bytes; }
    bool operator!=(const HashedId3& other) const noexcept { return !(*this == other); }
};

struct HashedId8 {
    std::array<std::uint8_t, 8> bytes{};

    bool operator==(const HashedId8& other) const noexcept { return bytes == other.bytes; }
    bool operator!=(const HashedId8& other) const noexcept { return !(*this == other); }
    bool operator<(const HashedId8& other) const noexcept { return bytes < other.bytes; }
};

struct HashedId32 {
    std::array<std::uint8_t, 32> bytes{};

    bool operator==(const HashedId32& other) const noexcept { return bytes == other.bytes; }
    bool operator!=(const HashedId32& other) const noexcept { return !(*this == other); }
};

// The library keeps all geographic values in the 1609.2 fixed-point unit:
// 1/10 microdegree (10^-7 degree).  Latitude is in [-90, 90] degrees and
// longitude in [-180, 180] degrees, therefore:
//   latitude  in [-900000000, 900000000]
//   longitude in [-1800000000, 1800000000]
struct GeoCoordinate {
    std::int32_t latitude = 0;
    std::int32_t longitude = 0;

    bool operator==(const GeoCoordinate& other) const noexcept {
        return latitude == other.latitude && longitude == other.longitude;
    }
};

bool isValidGeoCoordinate(const GeoCoordinate& c) noexcept;

} // namespace cv2x

namespace std {

template <>
struct hash<cv2x::HashedId3> {
    std::size_t operator()(const cv2x::HashedId3& id) const noexcept {
        std::size_t h = 1469598103934665603ULL;
        for (std::uint8_t b : id.bytes) {
            h ^= static_cast<std::size_t>(b);
            h *= 1099511628211ULL;
        }
        return h;
    }
};

template <>
struct hash<cv2x::HashedId8> {
    std::size_t operator()(const cv2x::HashedId8& id) const noexcept {
        std::size_t h = 1469598103934665603ULL;
        for (std::uint8_t b : id.bytes) {
            h ^= static_cast<std::size_t>(b);
            h *= 1099511628211ULL;
        }
        return h;
    }
};

template <>
struct hash<cv2x::HashedId32> {
    std::size_t operator()(const cv2x::HashedId32& id) const noexcept {
        std::size_t h = 1469598103934665603ULL;
        for (std::uint8_t b : id.bytes) {
            h ^= static_cast<std::size_t>(b);
            h *= 1099511628211ULL;
        }
        return h;
    }
};

} // namespace std

#endif // CV2X_COMMON_HPP
