// pe_guard_verify.cpp
//
// Report helpers, public overloads and issue-code naming for the PE32+
// CFG/XFG verification library.

#include "pe_guard_verify.hpp"

#include <algorithm>

namespace peguard {

bool VerifyReport::has_error() const noexcept {
    return std::any_of(issues.begin(), issues.end(), [](const Issue& issue) {
        return issue.severity == IssueSeverity::kError;
    });
}

std::vector<Issue> VerifyReport::errors() const {
    std::vector<Issue> result;
    for (const Issue& issue : issues) {
        if (issue.severity == IssueSeverity::kError) {
            result.push_back(issue);
        }
    }
    return result;
}

std::vector<Issue> VerifyReport::warnings() const {
    std::vector<Issue> result;
    for (const Issue& issue : issues) {
        if (issue.severity == IssueSeverity::kWarning) {
            result.push_back(issue);
        }
    }
    return result;
}

VerifyReport verify_pe32_guard(const std::vector<std::uint8_t>& image,
                               const VerifyPolicy& policy) {
    return verify_pe32_guard(image.data(), image.size(), policy);
}

const char* issue_code_name(IssueCode code) noexcept {
    switch (code) {
        case IssueCode::kInputTooSmall:
            return "INPUT_TOO_SMALL";
        case IssueCode::kInvalidDosSignature:
            return "INVALID_DOS_SIGNATURE";
        case IssueCode::kElfNewHeaderOutOfBounds:
            return "ELFANEW_HEADER_OUT_OF_BOUNDS";
        case IssueCode::kInvalidPeSignature:
            return "INVALID_PE_SIGNATURE";
        case IssueCode::kUnsupportedMachine:
            return "UNSUPPORTED_MACHINE";
        case IssueCode::kInvalidOptionalHeaderMagic:
            return "INVALID_OPTIONAL_HEADER_MAGIC";
        case IssueCode::kTruncatedOptionalHeader:
            return "TRUNCATED_OPTIONAL_HEADER";
        case IssueCode::kDataDirectoryOutOfBounds:
            return "DATA_DIRECTORY_OUT_OF_BOUNDS";
        case IssueCode::kSectionTableOutOfBounds:
            return "SECTION_TABLE_OUT_OF_BOUNDS";
        case IssueCode::kTooManySections:
            return "TOO_MANY_SECTIONS";
        case IssueCode::kSectionVirtualOverlap:
            return "SECTION_VIRTUAL_OVERLAP";
        case IssueCode::kSectionRawOverlap:
            return "SECTION_RAW_OVERLAP";
        case IssueCode::kRvaNotMapped:
            return "RVA_NOT_MAPPED";
        case IssueCode::kRvaRangeOutOfBounds:
            return "RVA_RANGE_OUT_OF_BOUNDS";
        case IssueCode::kVaOutsideImage:
            return "VA_OUTSIDE_IMAGE";
        case IssueCode::kLoadConfigMissing:
            return "LOAD_CONFIG_MISSING";
        case IssueCode::kLoadConfigTruncated:
            return "LOAD_CONFIG_TRUNCATED";
        case IssueCode::kLoadConfigSizeMismatch:
            return "LOAD_CONFIG_SIZE_MISMATCH";
        case IssueCode::kMissingGuardCf:
            return "MISSING_GUARD_CF";
        case IssueCode::kMissingHighEntropyVa:
            return "MISSING_HIGH_ENTROPY_VA";
        case IssueCode::kMissingDynamicBase:
            return "MISSING_DYNAMIC_BASE";
        case IssueCode::kMissingNxCompat:
            return "MISSING_NX_COMPAT";
        case IssueCode::kGuardFlagsMismatch:
            return "GUARD_FLAGS_MISMATCH";
        case IssueCode::kMissingGuardInstrumented:
            return "MISSING_GUARD_INSTRUMENTED";
        case IssueCode::kMissingGuardFunctionTable:
            return "MISSING_GUARD_FUNCTION_TABLE";
        case IssueCode::kGuardTablePointerMissing:
            return "GUARD_TABLE_POINTER_MISSING";
        case IssueCode::kGuardTableSizeInconsistent:
            return "GUARD_TABLE_SIZE_INCONSISTENT";
        case IssueCode::kInvalidGuardStride:
            return "INVALID_GUARD_STRIDE";
        case IssueCode::kHiddenTargetInStridePadding:
            return "HIDDEN_TARGET_IN_STRIDE_PADDING";
        case IssueCode::kGuardRvaUnsorted:
            return "GUARD_RVA_UNSORTED";
        case IssueCode::kGuardRvaDuplicate:
            return "GUARD_RVA_DUPLICATE";
        case IssueCode::kGuardTargetNotExecutable:
            return "GUARD_TARGET_NOT_EXECUTABLE";
        case IssueCode::kGuardTargetWritableSection:
            return "GUARD_TARGET_WRITABLE_SECTION";
        case IssueCode::kGuardTargetInSectionHole:
            return "GUARD_TARGET_IN_SECTION_HOLE";
        case IssueCode::kGuardTargetInsideImportDirectory:
            return "GUARD_TARGET_INSIDE_IMPORT_DIRECTORY";
        case IssueCode::kGuardTableOutOfBounds:
            return "GUARD_TABLE_OUT_OF_BOUNDS";
        case IssueCode::kExportSuppressionFlagConflict:
            return "EXPORT_SUPPRESSION_FLAG_CONFLICT";
        case IssueCode::kExportSuppressionTableInvalid:
            return "EXPORT_SUPPRESSION_TABLE_INVALID";
        case IssueCode::kPdataSizeInvalid:
            return "PDATA_SIZE_INVALID";
        case IssueCode::kPdataEntryOutOfBounds:
            return "PDATA_ENTRY_OUT_OF_BOUNDS";
        case IssueCode::kPdataTargetNotExecutable:
            return "PDATA_TARGET_NOT_EXECUTABLE";
        case IssueCode::kPdataTargetNotInGuardTable:
            return "PDATA_TARGET_NOT_IN_GUARD_TABLE";
        case IssueCode::kExportDirectoryInvalid:
            return "EXPORT_DIRECTORY_INVALID";
        case IssueCode::kExportTargetNotExecutable:
            return "EXPORT_TARGET_NOT_EXECUTABLE";
        case IssueCode::kExportTargetNotInGuardTable:
            return "EXPORT_TARGET_NOT_IN_GUARD_TABLE";
        case IssueCode::kAddressOfEntryPointInvalid:
            return "ADDRESS_OF_ENTRY_POINT_INVALID";
        case IssueCode::kIntegerOverflow:
            return "INTEGER_OVERFLOW";
        case IssueCode::kInternalError:
            return "INTERNAL_ERROR";
    }
    return "UNKNOWN_ISSUE";
}

// ByteReader lives in pe_guard_pe_structs.hpp so every translation unit can
// share the same bounds-checked accessor.

}  // namespace peguard
