#include "radix_audit/types.hpp"

namespace radix_audit {

bool hasErrors(const Report& report) {
    for (const Finding& finding : report) {
        if (finding.severity == Severity::Error) {
            return true;
        }
    }
    return false;
}

const char* findingCodeName(FindingCode code) {
    switch (code) {
        case FindingCode::None: return "NONE";
        case FindingCode::TruncatedEntry: return "TRUNCATED_ENTRY";
        case FindingCode::PatbReadFailed: return "PATB_READ_FAILED";
        case FindingCode::PrtbReadFailed: return "PRTB_READ_FAILED";
        case FindingCode::PatbFieldInvalid: return "PATB_FIELD_INVALID";
        case FindingCode::PatbFormatUnsupported: return "PATB_FORMAT_UNSUPPORTED";
        case FindingCode::RtsEncodingInvalid: return "RTS_ENCODING_INVALID";
        case FindingCode::RpdsInvalid: return "RPDS_INVALID";
        case FindingCode::PrtsEncodingInvalid: return "PRTS_ENCODING_INVALID";
        case FindingCode::PrtbTableOutOfRange: return "PRTB_TABLE_OUT_OF_RANGE";
        case FindingCode::PrtbPointerOutOfWhitelist: return "PRTB_POINTER_OUT_OF_WHITELIST";
        case FindingCode::PrtbSecondDwordReserved: return "PRTB_SECOND_DWORD_RESERVED";
        case FindingCode::PidOutsidePrtb: return "PID_OUTSIDE_PRTB";
        case FindingCode::RootPointerMisaligned: return "ROOT_POINTER_MISALIGNED";
        case FindingCode::RootPointerOutOfWhitelist: return "ROOT_POINTER_OUT_OF_WHITELIST";
        case FindingCode::RootTableUnreadable: return "ROOT_TABLE_UNREADABLE";
        case FindingCode::DirectoryNlsTooSmall: return "DIRECTORY_NLS_TOO_SMALL";
        case FindingCode::DirectoryNlsExceedsAddressBits: return "DIRECTORY_NLS_EXCEEDS_ADDRESS_BITS";
        case FindingCode::DirectoryPointerMisaligned: return "DIRECTORY_POINTER_MISALIGNED";
        case FindingCode::DirectoryPointerOutOfWhitelist: return "DIRECTORY_POINTER_OUT_OF_WHITELIST";
        case FindingCode::DirectoryTableUnreadable: return "DIRECTORY_TABLE_UNREADABLE";
        case FindingCode::DepthLimitExceeded: return "DEPTH_LIMIT_EXCEEDED";
        case FindingCode::TableTooLarge: return "TABLE_TOO_LARGE";
        case FindingCode::EntryReadFailed: return "ENTRY_READ_FAILED";
        case FindingCode::AddressWrap: return "ADDRESS_WRAP";
        case FindingCode::LeafPageSizeInvalid: return "LEAF_PAGE_SIZE_INVALID";
        case FindingCode::LeafRpnMisaligned: return "LEAF_RPN_MISALIGNED";
        case FindingCode::LeafPhysicalOverflow: return "LEAF_PHYSICAL_OVERFLOW";
        case FindingCode::LeafPhysicalOutOfWhitelist: return "LEAF_PHYSICAL_OUT_OF_WHITELIST";
        case FindingCode::WriteExecuteConflict: return "WRITE_EXECUTE_CONFLICT";
        case FindingCode::ReservedSwBitsSet: return "RESERVED_SW_BITS_SET";
        case FindingCode::PointerCycle: return "POINTER_CYCLE";
        case FindingCode::TlbieIntervalInvalid: return "TLBIE_INTERVAL_INVALID";
        case FindingCode::TlbieMissingContext: return "TLBIE_MISSING_CONTEXT";
        case FindingCode::TlbieCoverageGap: return "TLBIE_COVERAGE_GAP";
        case FindingCode::TlbieLocalInvalidation: return "TLBIE_LOCAL_INVALIDATION";
    }
    return "UNKNOWN";
}

const char* severityName(Severity severity) {
    switch (severity) {
        case Severity::Info: return "INFO";
        case Severity::Warning: return "WARNING";
        case Severity::Error: return "ERROR";
    }
    return "UNKNOWN";
}

}  // namespace radix_audit
