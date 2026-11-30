// pe_guard_verify.hpp
//
// Zero-dependency PE32+ Control Flow Guard / eXtended Flow Guard static
// verification library.
//
// The library parses a raw PE32+ (64-bit Portable Executable) byte stream,
// validates the structural integrity of the image, decodes
// IMAGE_LOAD_CONFIG_DIRECTORY64 together with every CFG auxiliary table
// (GuardCFFunctionTable / GuardLongJumpTargetTable / GuardEHContinuationTable),
// and cross-checks the exception directory (.pdata) and the export directory
// against the declared guard targets.
//
// The implementation performs no memory mapping of untrusted input: every
// field access goes through bounds-checked byte readers, so malformed or
// truncated images can never trigger out-of-bounds reads.

#ifndef PE_GUARD_VERIFY_HPP
#define PE_GUARD_VERIFY_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace peguard {

// Machine types accepted by the verifier (PE32+ images only).
constexpr std::uint16_t kImageFileMachineAmd64 = 0x8664u;
constexpr std::uint16_t kImageFileMachineArm64 = 0xAA64u;

// Optional header magic for PE32+.
constexpr std::uint16_t kImageNtOptionalHdr64Magic = 0x020Bu;

// DllCharacteristics mitigation bits.
constexpr std::uint16_t kImageDllCharacteristicHighEntropyVa = 0x0020u;
constexpr std::uint16_t kImageDllCharacteristicDynamicBase = 0x0040u;
constexpr std::uint16_t kImageDllCharacteristicNxCompat = 0x0100u;
constexpr std::uint16_t kImageDllCharacteristicGuardCf = 0x4000u;

// Section characteristic bits relevant to the verifier.
constexpr std::uint32_t kImageScnMemExecute = 0x20000000u;
constexpr std::uint32_t kImageScnMemRead = 0x40000000u;
constexpr std::uint32_t kImageScnMemWrite = 0x80000000u;

// Data directory indices.
constexpr std::uint32_t kDirEntryExport = 0u;
constexpr std::uint32_t kDirEntryImport = 1u;
constexpr std::uint32_t kDirEntryException = 3u;
constexpr std::uint32_t kDirEntryLoadConfig = 10u;
constexpr std::uint32_t kMinDataDirectoryCount = 16u;

// IMAGE_GUARD_* flag bits.
constexpr std::uint32_t kImageGuardCfInstrumented = 0x00000100u;
constexpr std::uint32_t kImageGuardCfFunctionTablePresent = 0x00000400u;
constexpr std::uint32_t kImageGuardSecurityCookieInUse = 0x00001000u;
constexpr std::uint32_t kImageGuardCfEnableExportSuppression = 0x00000800u;
constexpr std::uint32_t kImageGuardCfLongJumpTablePresent = 0x00010000u;
constexpr std::uint32_t kImageGuardEhContinuationTablePresent = 0x00400000u;
constexpr std::uint32_t kImageGuardXfgEnabled = 0x00800000u;
constexpr std::uint32_t kImageGuardCfExportSuppressionInfoPresent = 0x00002000u;
constexpr std::uint32_t kImageGuardCfFunctionTableSizeMask = 0xF0000000u;
constexpr std::uint32_t kImageGuardCfFunctionTableSizeShift = 28u;

// IMAGE_RUNTIME_FUNCTION_ENTRY size.
constexpr std::uint32_t kRuntimeFunctionEntrySize = 12u;

enum class IssueSeverity {
    kError,
    kWarning,
};

enum class IssueCode {
    kInputTooSmall,
    kInvalidDosSignature,
    kElfNewHeaderOutOfBounds,
    kInvalidPeSignature,
    kUnsupportedMachine,
    kInvalidOptionalHeaderMagic,
    kTruncatedOptionalHeader,
    kDataDirectoryOutOfBounds,
    kSectionTableOutOfBounds,
    kTooManySections,
    kSectionVirtualOverlap,
    kSectionRawOverlap,
    kRvaNotMapped,
    kRvaRangeOutOfBounds,
    kVaOutsideImage,
    kLoadConfigMissing,
    kLoadConfigTruncated,
    kLoadConfigSizeMismatch,
    kMissingGuardCf,
    kMissingHighEntropyVa,
    kMissingDynamicBase,
    kMissingNxCompat,
    kGuardFlagsMismatch,
    kMissingGuardInstrumented,
    kMissingGuardFunctionTable,
    kGuardTablePointerMissing,
    kGuardTableSizeInconsistent,
    kInvalidGuardStride,
    kHiddenTargetInStridePadding,
    kGuardRvaUnsorted,
    kGuardRvaDuplicate,
    kGuardTargetNotExecutable,
    kGuardTargetWritableSection,
    kGuardTargetInSectionHole,
    kGuardTargetInsideImportDirectory,
    kGuardTableOutOfBounds,
    kExportSuppressionFlagConflict,
    kExportSuppressionTableInvalid,
    kPdataSizeInvalid,
    kPdataEntryOutOfBounds,
    kPdataTargetNotExecutable,
    kPdataTargetNotInGuardTable,
    kExportDirectoryInvalid,
    kExportTargetNotExecutable,
    kExportTargetNotInGuardTable,
    kAddressOfEntryPointInvalid,
    kIntegerOverflow,
    kInternalError,
};

struct Issue {
    IssueSeverity severity = IssueSeverity::kError;
    IssueCode code = IssueCode::kInternalError;
    std::uint32_t rva = 0;
    std::string message;
};

struct SectionInfo {
    std::string name;
    std::uint32_t virtual_address = 0;
    std::uint32_t virtual_size = 0;
    std::uint32_t raw_offset = 0;
    std::uint32_t raw_size = 0;
    std::uint32_t characteristics = 0;

    bool is_executable() const noexcept {
        return (characteristics & kImageScnMemExecute) != 0u;
    }

    bool is_writable() const noexcept {
        return (characteristics & kImageScnMemWrite) != 0u;
    }
};

struct GuardTableInfo {
    bool present = false;
    std::uint64_t entry_count = 0;
    std::uint32_t element_stride = 0;  // 4 + extra stride bytes (XFG).
    std::uint32_t table_rva = 0;
    std::uint32_t table_size = 0;
};

struct VerifyPolicy {
    // Require HIGH_ENTROPY_VA / DYNAMIC_BASE / NX_COMPAT alongside GUARD_CF.
    bool require_high_entropy_va = true;
    bool require_dynamic_base = true;
    bool require_nx_compat = true;

    // Require every RUNTIME_FUNCTION begin RVA to appear in the CFG
    // function table. Real toolchains generally satisfy this for fully
    // instrumented images; disable for relaxed auditing.
    bool require_pdata_in_guard_table = true;

    // Require exported function RVAs to appear in the CFG function table.
    bool require_exports_in_guard_table = true;

    // Require AddressOfEntryPoint to resolve to an executable section.
    bool require_executable_entry_point = true;
};

struct VerifyReport {
    bool valid = false;
    std::uint64_t image_base = 0;
    std::uint32_t size_of_image = 0;
    std::uint32_t guard_flags = 0;
    std::uint32_t extra_stride = 0;
    bool xfg_enabled = false;
    bool export_suppression_enabled = false;
    std::vector<SectionInfo> sections;
    GuardTableInfo cf_function_table;
    GuardTableInfo long_jump_table;
    GuardTableInfo eh_continuation_table;
    std::vector<Issue> issues;

    bool has_error() const noexcept;
    std::vector<Issue> errors() const;
    std::vector<Issue> warnings() const;
};

// Verifies a raw PE32+ image. Never throws: all failures are reported through
// VerifyReport::issues. The pointed-to bytes must remain valid for the call.
VerifyReport verify_pe32_guard(const std::uint8_t* data,
                               std::size_t size,
                               const VerifyPolicy& policy = VerifyPolicy{});

VerifyReport verify_pe32_guard(const std::vector<std::uint8_t>& image,
                               const VerifyPolicy& policy = VerifyPolicy{});

// Human-readable name of an issue code (stable ASCII identifiers).
const char* issue_code_name(IssueCode code) noexcept;

}  // namespace peguard

#endif  // PE_GUARD_VERIFY_HPP
