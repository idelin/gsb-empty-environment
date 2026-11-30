#include "capsule_audit/types.hpp"

namespace capsule_audit {

const char* status_name(AuditStatus status) {
    switch (status) {
        case AuditStatus::Ok:
            return "OK";
        case AuditStatus::InvalidArgument:
            return "INVALID_ARGUMENT";
        case AuditStatus::SgListCycle:
            return "SG_LIST_CYCLE";
        case AuditStatus::SgDescriptorOverlap:
            return "SG_DESCRIPTOR_OVERLAP";
        case AuditStatus::SgDataBlockOverlap:
            return "SG_DATA_BLOCK_OVERLAP";
        case AuditStatus::SgDescriptorDataOverlap:
            return "SG_DESCRIPTOR_DATA_OVERLAP";
        case AuditStatus::SgAddressWrap:
            return "SG_ADDRESS_WRAP";
        case AuditStatus::SgTooManyDescriptors:
            return "SG_TOO_MANY_DESCRIPTORS";
        case AuditStatus::SgTooManyContinuations:
            return "SG_TOO_MANY_CONTINUATIONS";
        case AuditStatus::SgTotalSizeOverflow:
            return "SG_TOTAL_SIZE_OVERFLOW";
        case AuditStatus::MemoryNotBacked:
            return "MEMORY_NOT_BACKED";
        case AuditStatus::SmramOverlapViolation:
            return "SMRAM_OVERLAP_VIOLATION";
        case AuditStatus::MmioOverlapViolation:
            return "MMIO_OVERLAP_VIOLATION";
        case AuditStatus::AcpiNvsOverlapViolation:
            return "ACPI_NVS_OVERLAP_VIOLATION";
        case AuditStatus::ReservedOverlapViolation:
            return "RESERVED_OVERLAP_VIOLATION";
        case AuditStatus::OutsideDram:
            return "OUTSIDE_DRAM";
        case AuditStatus::CapsuleTooSmall:
            return "CAPSULE_TOO_SMALL";
        case AuditStatus::CapsuleSizeMismatch:
            return "CAPSULE_SIZE_MISMATCH";
        case AuditStatus::CapsuleHeaderInvalid:
            return "CAPSULE_HEADER_INVALID";
        case AuditStatus::CapsuleGuidUnauthorized:
            return "CAPSULE_GUID_UNAUTHORIZED";
        case AuditStatus::CapsuleFlagsInvalid:
            return "CAPSULE_FLAGS_INVALID";
        case AuditStatus::FmpHeaderInvalid:
            return "FMP_HEADER_INVALID";
        case AuditStatus::FmpItemOffsetOutOfRange:
            return "FMP_ITEM_OFFSET_OUT_OF_RANGE";
        case AuditStatus::FmpItemHeaderOutOfRange:
            return "FMP_ITEM_HEADER_OUT_OF_RANGE";
        case AuditStatus::FmpItemsOverlap:
            return "FMP_ITEMS_OVERLAP";
    }
    return "UNKNOWN_STATUS";
}

}  // namespace capsule_audit
