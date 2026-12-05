#pragma once

#include <string>
#include <utility>

namespace ti::secure {

enum class ErrorCode {
    Ok = 0,

    DerTruncated,
    DerInvalidTag,
    DerUnsupportedTag,
    DerIndefiniteLength,
    DerNonMinimalLength,
    DerLengthOverflow,
    DerTrailingData,
    DerDepthExceeded,
    DerInvalidStructure,
    DerIntegerNegative,
    DerIntegerNonMinimal,
    DerIntegerOverflow,
    DerInvalidBoolean,
    DerInvalidBitString,
    DerInvalidOid,

    FirmwareHeaderInvalid,
    FirmwareRangeInvalid,

    CertificateStructureInvalid,
    CertificateExtensionMissing,
    CertificateExtensionDuplicate,
    CertificateExtensionInvalid,
    CertificateSignatureAlgorithmMismatch,

    KeyCountInvalid,
    RootKeyHashMismatch,
    RootKeyRevoked,
    SignatureRejected,
    ImageTypeMismatch,
    ImageLengthMismatch,
    ImageDigestMismatch,
    SoftwareRevisionRollback,
    DebugUidMismatch,
    DebugMaskInvalid,

    FwlRegionLimit,
    FwlInvalidRegion,
    FwlMisalignedAddress,
    FwlAddressOutOfRange,
    FwlNotOwner,
    FwlRegionLocked,
    FwlIndexOutOfRange,
    FwlInvalidRequest,
};

struct Error {
    ErrorCode code = ErrorCode::Ok;
    std::string message;
    std::size_t offset = 0;

    [[nodiscard]] bool ok() const noexcept { return code == ErrorCode::Ok; }
};

inline Error make_error(ErrorCode code, std::string message, std::size_t offset = 0) {
    return Error{code, std::move(message), offset};
}

}  // namespace ti::secure
