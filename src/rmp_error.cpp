#include "rmp_audit/rmp_error.hpp"

namespace rmp_audit {

const char* status_name(RmpStatus status) noexcept {
    switch (status) {
        case RmpStatus::Ok:
            return "Ok";
        case RmpStatus::BufferTooShort:
            return "BufferTooShort";
        case RmpStatus::InvalidImageLength:
            return "InvalidImageLength";
        case RmpStatus::ReservedBitsSet:
            return "ReservedBitsSet";
        case RmpStatus::InvalidPageSizeEncoding:
            return "InvalidPageSizeEncoding";
        case RmpStatus::InvalidVmplPermissionMask:
            return "InvalidVmplPermissionMask";
        case RmpStatus::GpaNotPageAligned:
            return "GpaNotPageAligned";
        case RmpStatus::HugePagePfnNotAligned:
            return "HugePagePfnNotAligned";
        case RmpStatus::InvalidAsid:
            return "InvalidAsid";
        case RmpStatus::InvalidCommand:
            return "InvalidCommand";
        case RmpStatus::PfnAliasedToOtherAsid:
            return "PfnAliasedToOtherAsid";
        case RmpStatus::GpaMappedToMultiplePfns:
            return "GpaMappedToMultiplePfns";
        case RmpStatus::HugePageSubpageSplit:
            return "HugePageSubpageSplit";
        case RmpStatus::HugePageRegionOverlap:
            return "HugePageRegionOverlap";
        case RmpStatus::AssignmentSlotOccupied:
            return "AssignmentSlotOccupied";
        case RmpStatus::HvSetValidatedBit:
            return "HvSetValidatedBit";
        case RmpStatus::ImmutableWriteDenied:
            return "ImmutableWriteDenied";
        case RmpStatus::VmplIndexOutOfRange:
            return "VmplIndexOutOfRange";
        case RmpStatus::VmplAuthorityViolation:
            return "VmplAuthorityViolation";
        case RmpStatus::VmplPermissionWidening:
            return "VmplPermissionWidening";
        case RmpStatus::ValidatedRemapWithoutRevoke:
            return "ValidatedRemapWithoutRevoke";
        case RmpStatus::InvalidPvalidateTransition:
            return "InvalidPvalidateTransition";
        case RmpStatus::RmpEntryNotFound:
            return "RmpEntryNotFound";
    }
    return "UnknownRmpStatus";
}

}  // namespace rmp_audit
