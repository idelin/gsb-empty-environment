#pragma once

#include "gsb/sha256.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gsb::boot_guard {

constexpr std::uint64_t kFourGiB = 0x100000000ULL;
constexpr std::uint32_t kFitPointerPhysical = 0xFFFFFFC0U;
constexpr std::uint32_t kResetVectorPhysical = 0xFFFFFFF0U;
constexpr std::size_t kResetVectorWindowSize = 16U;
constexpr std::size_t kFitEntrySize = 16U;

// FIT signatures and entry type codes from the Intel Firmware Interface Table layout.
inline constexpr char kFitSignature[8] = {'_', 'F', 'I', 'T', '_', ' ', ' ', ' '};
inline constexpr char kKeyManifestSignature[8] = {'_', '_', 'K', 'E', 'Y', 'M', '_', '_'};
inline constexpr char kBootPolicySignature[8] = {'_', '_', 'A', 'C', 'B', 'P', '_', '_'};
inline constexpr char kBpmHeaderTag[4] = {'B', 'P', 'M', 'H'};
inline constexpr char kIbssTag[4] = {'I', 'B', 'B', 'S'};
inline constexpr char kPmsgTag[4] = {'P', 'M', 'S', 'G'};

enum class FitType : std::uint8_t {
    Header = 0x00,
    StartupAcm = 0x07,  // The task/platform convention identifies type 0x07 as Startup ACM.
    KeyManifest = 0x0B,
    BootPolicyManifest = 0x0C,
};

// IBBS policy flag bits. The verifier requires both security boots and shutdown action.
inline constexpr std::uint32_t kPolicyVerifiedBoot = 0x00000001U;
inline constexpr std::uint32_t kPolicyMeasuredBoot = 0x00000002U;

// IBBS segment flag bit zero marks an OBB segment. All segments with this bit clear are IBB.
inline constexpr std::uint32_t kIbbSegmentFlagObb = 0x00000001U;

// Error action encoded in the canonical IBBS structure.
inline constexpr std::uint32_t kPolicyActionContinue = 0x00U;
inline constexpr std::uint32_t kPolicyActionHalt = 0x01U;
inline constexpr std::uint32_t kPolicyActionReboot = 0x02U;
inline constexpr std::uint32_t kPolicyActionEnforceShutdown = 0x03U;

// Intel hash algorithm identifier used by Boot Guard manifests for SHA-256.
inline constexpr std::uint32_t kHashAlgorithmSha256 = 0x0000000BU;

enum class ErrorCode {
    Ok = 0,
    ImageNull,
    ImageTooSmall,
    ImageTooLarge,
    SpiMappingInvalid,
    PssCallbackMissing,
    FitPointerOutOfRange,
    FitTruncated,
    FitSignatureInvalid,
    FitChecksumInvalid,
    FitEntryCountInvalid,
    FitEntryTruncated,
    FitEntryChecksumInvalid,
    FitAddressOutOfRange,
    FitSizeInvalid,
    FitEntryOverlap,
    FitTypeMissing,
    KmTruncated,
    KmSignatureInvalid,
    KmFormatUnsupported,
    KmTypeInvalid,
    KmHashListInvalid,
    KmSignatureBlockInvalid,
    KmTotalSizeMismatch,
    KmSvnRollback,
    KmPssVerificationFailed,
    BpmTruncated,
    BpmSignatureInvalid,
    BpmFormatUnsupported,
    BpmTypeInvalid,
    BpmElementInvalid,
    BpmTotalSizeMismatch,
    BpmSvnRollback,
    BpmVerifiedBootDisabled,
    BpmMeasuredBootDisabled,
    BpmErrorActionInvalid,
    BpmKeyNotAuthorized,
    BpmPssVerificationFailed,
    IbbSegmentCountInvalid,
    IbbSegmentRecordSizeInvalid,
    IbbSegmentRangeInvalid,
    IbbSegmentWrap,
    IbbSegmentOverlap,
    IbbNoVerifiedSegments,
    ResetVectorNotCovered,
    IbbUncoveredGap,
    IbbDigestMismatch,
    InternalError,
};

const char* error_code_name(ErrorCode code) noexcept;

/// RSA-PSS verification is supplied by the signing pipeline/integrator.
///
/// The callback receives the embedded public key, the exact signed manifest prefix,
/// and the raw PSS signature. It must return true only when the signature is valid.
using PssVerifyCallback = bool (*)(const std::uint8_t* public_key,
                                   std::size_t public_key_size,
                                   const std::uint8_t* signed_message,
                                   std::size_t signed_message_size,
                                   const std::uint8_t* signature,
                                   std::size_t signature_size,
                                   void* user_data);

struct FitEntry {
    std::uint64_t physical_address = 0;
    std::uint32_t size_units = 0;  // Raw 24-bit FIT size field, in 16-byte paragraphs.
    std::uint64_t component_size = 0;
    std::uint16_t version = 0;
    std::uint8_t type_byte = 0;
    std::uint8_t type = 0;
    bool checksum_valid_flag = false;
    std::uint8_t checksum = 0;
    std::size_t image_offset = 0;
    std::size_t component_offset = 0;
};

struct KeyManifestInfo {
    std::array<std::uint8_t, 8> magic{};
    std::uint8_t format_major = 0;
    std::uint8_t format_minor = 0;
    std::uint16_t manifest_type = 0;
    std::uint32_t svn = 0;  // KMSVN
    std::uint32_t id = 0;   // KMID
    std::uint32_t total_size = 0;
    std::vector<Sha256Digest> authorized_key_hashes;
    std::vector<std::uint8_t> signing_public_key;
    std::vector<std::uint8_t> signature;
    std::size_t signed_size = 0;
    std::size_t raw_size = 0;
    std::vector<std::uint8_t> raw;
};

struct IbbSegment {
    std::uint32_t base = 0;
    std::uint32_t length = 0;
    std::uint32_t flags = 0;
    std::uint64_t end = 0;

    bool is_obb() const noexcept {
        return (flags & kIbbSegmentFlagObb) != 0;
    }
};

struct BootPolicyManifestInfo {
    std::array<std::uint8_t, 8> magic{};
    std::uint8_t format_major = 0;
    std::uint8_t format_minor = 0;
    std::uint16_t manifest_type = 0;
    std::uint32_t svn = 0;  // BPMSVN
    std::uint32_t id = 0;
    std::uint32_t total_size = 0;
    std::uint32_t policy_flags = 0;
    std::uint32_t error_action = 0;
    std::uint32_t hash_algorithm = 0;
    Sha256Digest declared_ibb_digest{};
    std::vector<IbbSegment> segments;
    std::vector<std::uint8_t> signing_public_key;
    std::vector<std::uint8_t> signature;
    std::size_t signed_size = 0;
    std::size_t raw_size = 0;
    std::vector<std::uint8_t> raw;
};

struct Issue {
    ErrorCode code = ErrorCode::Ok;
    std::string message;
};

struct VerificationReport {
    bool valid = false;
    ErrorCode error = ErrorCode::Ok;
    std::vector<Issue> issues;
    std::vector<FitEntry> fit_entries;
    KeyManifestInfo key_manifest;
    BootPolicyManifestInfo boot_policy;
    Sha256Digest calculated_ibb_digest{};
    bool km_signature_verified = false;
    bool bpm_signature_verified = false;
};

struct VerifyOptions {
    /// Minimum accepted KMSVN and BPMSVN. Use WithPlatformSvnFloor for one fuse baseline.
    std::uint32_t km_svn_floor = 0;
    std::uint32_t bpm_svn_floor = 0;

    /// Physical base of the raw SPI image. UINT64_MAX means top-align the image at 4 GiB.
    std::uint64_t spi_base = 0xffffffffffffffffULL;

    bool verify_signatures = true;
    bool require_startup_acm = true;
    std::uint64_t reset_vector = kResetVectorPhysical;

    PssVerifyCallback pss_verify = nullptr;
    void* pss_user_data = nullptr;

    static VerifyOptions WithPlatformSvnFloor(std::uint32_t svn_floor) noexcept {
        VerifyOptions options;
        options.km_svn_floor = svn_floor;
        options.bpm_svn_floor = svn_floor;
        return options;
    }
};

/// Verify a complete raw SPI flash image containing a FIT pointer at 0xFFFFFFC0.
VerificationReport verify_boot_guard_image(const std::uint8_t* image,
                                           std::size_t image_size,
                                           const VerifyOptions& options);

/// Parse a standalone Key Manifest buffer. The buffer may include FIT padding.
ErrorCode parse_key_manifest(const std::uint8_t* data,
                             std::size_t size,
                             KeyManifestInfo& manifest,
                             std::string& error_message);

/// Parse a standalone Boot Policy Manifest buffer. The buffer may include FIT padding.
ErrorCode parse_boot_policy_manifest(const std::uint8_t* data,
                                     std::size_t size,
                                     BootPolicyManifestInfo& manifest,
                                     std::string& error_message);

}  // namespace gsb::boot_guard
