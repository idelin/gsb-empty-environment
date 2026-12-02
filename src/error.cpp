#include "ffa_verify/error.hpp"

namespace ffa_verify {

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok: return "OK";
        case ErrorCode::NullBuffer: return "null buffer";
        case ErrorCode::BufferTooShort: return "buffer too short";
        case ErrorCode::OffsetOverflow: return "offset arithmetic overflow";
        case ErrorCode::OffsetOutOfBounds: return "offset outside buffer";
        case ErrorCode::InvalidHeader: return "invalid transaction header";
        case ErrorCode::InvalidEndpointSize: return "invalid endpoint descriptor size";
        case ErrorCode::InvalidEndpointCount: return "invalid endpoint count";
        case ErrorCode::EndpointArrayOutOfBounds: return "endpoint array outside buffer";
        case ErrorCode::InvalidEndpointOffsetAlignment: return "endpoint offset is not aligned";
        case ErrorCode::DuplicateEndpointId: return "duplicate endpoint id";
        case ErrorCode::InvalidAccessPermission: return "invalid access permission";
        case ErrorCode::WriteExecuteCombination: return "writable executable permission is forbidden";
        case ErrorCode::ReservedBitsSet: return "reserved bits are nonzero";
        case ErrorCode::InvalidMemoryAttributes: return "invalid memory attributes";
        case ErrorCode::InvalidTransactionFlags: return "invalid transaction flags";
        case ErrorCode::TransactionTypeMismatch: return "transaction type does not match operation";
        case ErrorCode::InvalidCompositeOffset: return "invalid composite region offset";
        case ErrorCode::CompositeHeaderOutOfBounds: return "composite header outside buffer";
        case ErrorCode::AddressRangeArrayOutOfBounds: return "address range array outside buffer";
        case ErrorCode::InvalidPageAlignment: return "address is not 4 KiB aligned";
        case ErrorCode::ZeroPageCount: return "address range page count is zero";
        case ErrorCode::AddressWrap: return "address range wraps past 64-bit address space";
        case ErrorCode::OverlappingRanges: return "address ranges overlap";
        case ErrorCode::PageCountMismatch: return "total page count does not match range sum";
        case ErrorCode::EmptyEndpointSet: return "transaction has no endpoints";
        case ErrorCode::DonateRequiresSingleEndpoint: return "FFA_MEM_DONATE requires exactly one endpoint";
        case ErrorCode::InvalidTransactionKind: return "unknown transaction kind";
        case ErrorCode::HandleNotFound: return "unknown memory handle";
        case ErrorCode::HandleAlreadyExists: return "memory handle already exists";
        case ErrorCode::InvalidCaller: return "caller is not authorized for this handle";
        case ErrorCode::TagMismatch: return "tag does not match transaction";
        case ErrorCode::EndpointNotAuthorized: return "endpoint is not a participant";
        case ErrorCode::PermissionSubsetViolation: return "retrieved permissions exceed granted permissions";
        case ErrorCode::RetrieveStateInvalid: return "retrieve is not valid in current state";
        case ErrorCode::RelinquishStateInvalid: return "relinquish is not valid in current state";
        case ErrorCode::ReclaimBeforeRelinquish: return "reclaim requested before all retrievals were relinquished";
        case ErrorCode::ReclaimStateInvalid: return "reclaim is not valid in current state";
        case ErrorCode::OwnershipTransferred: return "ownership was permanently transferred by donate";
        case ErrorCode::OverlappingActiveMemory: return "physical range overlaps an active transaction";
        case ErrorCode::InvalidRequest: return "invalid state-machine request";
        case ErrorCode::InternalError: return "internal verifier error";
    }
    return "unknown error";
}

}  // namespace ffa_verify
