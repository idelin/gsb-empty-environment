#include "profisafe_v26/error.hpp"

namespace profisafe::v26 {

Status make_status(ResultCode code, std::string message) {
    return Status{code, std::move(message)};
}

const char* result_code_name(ResultCode code) noexcept {
    switch (code) {
    case ResultCode::Ok: return "Ok";
    case ResultCode::InvalidArgument: return "InvalidArgument";
    case ResultCode::InvalidParameter: return "InvalidParameter";
    case ResultCode::ParameterCrcMismatch: return "ParameterCrcMismatch";
    case ResultCode::AddressConflict: return "AddressConflict";
    case ResultCode::TruncatedFrame: return "TruncatedFrame";
    case ResultCode::FrameLengthOutOfRange: return "FrameLengthOutOfRange";
    case ResultCode::UnsupportedCrcLength: return "UnsupportedCrcLength";
    case ResultCode::CrcMismatch: return "CrcMismatch";
    case ResultCode::ToggleMismatch: return "ToggleMismatch";
    case ResultCode::ReplayToggleFrozen: return "ReplayToggleFrozen";
    case ResultCode::MnrDesync: return "MnrDesync";
    case ResultCode::WatchdogTimeout: return "WatchdogTimeout";
    case ResultCode::PeerCommunicationFault: return "PeerCommunicationFault";
    case ResultCode::ActivateFv: return "ActivateFv";
    case ResultCode::AcknowledgementRequired: return "AcknowledgementRequired";
    case ResultCode::AcknowledgementNotReady: return "AcknowledgementNotReady";
    case ResultCode::NoPendingCycle: return "NoPendingCycle";
    case ResultCode::InvalidState: return "InvalidState";
    }
    return "Unknown";
}

} // namespace profisafe::v26
