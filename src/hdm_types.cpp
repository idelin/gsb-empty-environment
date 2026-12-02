#include "cxl/hdm/hdm_types.h"

#include <sstream>

namespace cxl {
namespace hdm {

const char* toString(HdmCode code) noexcept {
    switch (code) {
        case HdmCode::Ok: return "Ok";
        case HdmCode::TruncatedImage: return "TruncatedImage";
        case HdmCode::UnsupportedCapability: return "UnsupportedCapability";
        case HdmCode::UnsupportedRevision: return "UnsupportedRevision";
        case HdmCode::EmptyDecoderSet: return "EmptyDecoderSet";
        case HdmCode::SizeIsZero: return "SizeIsZero";
        case HdmCode::BaseNot256MbAligned: return "BaseNot256MbAligned";
        case HdmCode::SizeNot256MbAligned: return "SizeNot256MbAligned";
        case HdmCode::AddressRangeWraps64Bit:
            return "AddressRangeWraps64Bit";
        case HdmCode::ReservedControlBitsSet:
            return "ReservedControlBitsSet";
        case HdmCode::InvalidInterleaveWays:
            return "InvalidInterleaveWays";
        case HdmCode::InvalidInterleaveGranularity:
            return "InvalidInterleaveGranularity";
        case HdmCode::InvalidTargetType: return "InvalidTargetType";
        case HdmCode::CommitStateConflict: return "CommitStateConflict";
        case HdmCode::TargetCountMismatch: return "TargetCountMismatch";
        case HdmCode::GranularityLargerThanRange:
            return "GranularityLargerThanRange";
        case HdmCode::HpaRangeOverlap: return "HpaRangeOverlap";
        case HdmCode::OutsideCfmwsWindow: return "OutsideCfmwsWindow";
        case HdmCode::CfmwsWindowOverlap: return "CfmwsWindowOverlap";
        case HdmCode::CfmwsWindowInvalid: return "CfmwsWindowInvalid";
        case HdmCode::MissingParentWindow: return "MissingParentWindow";
        case HdmCode::InvalidTargetPort: return "InvalidTargetPort";
        case HdmCode::EndpointMustBeOneWay: return "EndpointMustBeOneWay";
        case HdmCode::DpaGapInCommitOrder: return "DpaGapInCommitOrder";
        case HdmCode::DpaRangeOverlap: return "DpaRangeOverlap";
        case HdmCode::DpaExceedsDeviceCapacity:
            return "DpaExceedsDeviceCapacity";
        case HdmCode::LockedDecoder: return "LockedDecoder";
        case HdmCode::HpaNotMapped: return "HpaNotMapped";
        case HdmCode::UnknownTargetPort: return "UnknownTargetPort";
        case HdmCode::InvalidArgument: return "InvalidArgument";
    }
    return "Unknown";
}

std::string ValidationReport::describe() const {
    std::ostringstream os;
    for (const HdmError& e : errors_) {
        os << "[" << toString(e.code) << "]";
        if (e.node_index != static_cast<std::size_t>(-1)) {
            os << " node=" << e.node_index;
        }
        if (e.decoder_index >= 0) {
            os << " decoder=" << e.decoder_index;
        }
        if (!e.detail.empty()) {
            os << " " << e.detail;
        }
        os << "\n";
    }
    return os.str();
}

}  // namespace hdm
}  // namespace cxl
