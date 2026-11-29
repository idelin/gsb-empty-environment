#ifndef LNK_AUDIT_LNK_AUDIT_HPP
#define LNK_AUDIT_LNK_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lnk_audit {

enum class AuditCode : std::uint8_t {
    InvalidArgument,
    FileTooSmall,
    HeaderSizeMismatch,
    ClsidMismatch,
    ReservedHeaderFieldNonZero,
    IdListSizeInvalid,
    IdListItemSizeInvalid,
    IdListItemTruncated,
    IdListMissingTerminator,
    IdListTrailingData,
    LinkInfoSizeInvalid,
    LinkInfoHeaderSizeInvalid,
    LinkInfoFlagsInvalid,
    LinkInfoOffsetOutOfRange,
    VolumeIdInvalid,
    CommonNetworkRelativeLinkInvalid,
    StringNotTerminated,
    InvalidUnicodeString,
    StringDataTruncated,
    StringDataEmbeddedNul,
    StringDataObfuscation,
    ExtraDataBlockTruncated,
    ExtraDataBlockSizeInvalid,
    ExtraDataKnownBlockLengthMismatch,
    ExtraDataDuplicateBlock,
    ExtraDataMissingTerminator,
    OverlayPayloadDetected,
    EnvironmentAnsiUnicodeMismatch,
    TargetPathConflict,
    SuspiciousEnvironmentTarget,
};

const char* to_string(AuditCode code) noexcept;

struct AuditOptions {
    std::size_t obfuscation_prefix_threshold = 64U;
};

struct Finding {
    AuditCode code = AuditCode::InvalidArgument;
    std::size_t offset = 0U;
    std::size_t length = 0U;
    std::string message;
};

struct AuditResult {
    std::vector<Finding> findings;

    bool ok() const noexcept;
    bool has(AuditCode code) const noexcept;
    const Finding* first(AuditCode code) const noexcept;
};

AuditResult audit(const std::uint8_t* data, std::size_t size,
                  const AuditOptions& options = AuditOptions{});

AuditResult audit(const std::vector<std::uint8_t>& data,
                  const AuditOptions& options = AuditOptions{});

}  // namespace lnk_audit

#endif  // LNK_AUDIT_LNK_AUDIT_HPP
