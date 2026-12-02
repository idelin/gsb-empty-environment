#pragma once

#include <string>

namespace profisafe::v26 {

enum class ResultCode {
    Ok = 0,
    InvalidArgument,
    InvalidParameter,
    ParameterCrcMismatch,
    AddressConflict,
    TruncatedFrame,
    FrameLengthOutOfRange,
    UnsupportedCrcLength,
    CrcMismatch,
    ToggleMismatch,
    ReplayToggleFrozen,
    MnrDesync,
    WatchdogTimeout,
    PeerCommunicationFault,
    ActivateFv,
    AcknowledgementRequired,
    AcknowledgementNotReady,
    NoPendingCycle,
    InvalidState,
};

struct Status {
    ResultCode code = ResultCode::Ok;
    std::string message;

    bool ok() const noexcept { return code == ResultCode::Ok; }
    explicit operator bool() const noexcept { return ok(); }
};

Status make_status(ResultCode code, std::string message = {});
const char* result_code_name(ResultCode code) noexcept;

} // namespace profisafe::v26
