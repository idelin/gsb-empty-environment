#pragma once

#include <string>
#include <utility>

namespace vtl {

enum class ErrorCode {
    Ok = 0,
    InvalidArgument,
    InvalidGpaAlignment,
    PageNotTracked,
    AlreadyMapped,
    NotLargePage,
    AlreadySplit,
    CoarseAliasSplit,
    FineGrainedOnCoarsePage,
    InsufficientPrivilege,
    ProtectedByVtl1,
    CrossVtlModification,
    Vtl1ExecInjectionDenied,
    HvciWxViolation,
    HvciExecLocked,
    TlbFlushRequired,
    SignatureInvalid,
    SignatureNotTrusted,
    EntryNotWhitelisted,
    EntryMisaligned,
    EntryNotExecutable,
    ProtectedRegisterDenied,
    NoActiveVtlCall,
    VtlCallAlreadyActive,
    InvalidVtlReturn,
};

inline const char* errorCodeName(ErrorCode code) {
    switch (code) {
    case ErrorCode::Ok: return "Ok";
    case ErrorCode::InvalidArgument: return "InvalidArgument";
    case ErrorCode::InvalidGpaAlignment: return "InvalidGpaAlignment";
    case ErrorCode::PageNotTracked: return "PageNotTracked";
    case ErrorCode::AlreadyMapped: return "AlreadyMapped";
    case ErrorCode::NotLargePage: return "NotLargePage";
    case ErrorCode::AlreadySplit: return "AlreadySplit";
    case ErrorCode::CoarseAliasSplit: return "CoarseAliasSplit";
    case ErrorCode::FineGrainedOnCoarsePage: return "FineGrainedOnCoarsePage";
    case ErrorCode::InsufficientPrivilege: return "InsufficientPrivilege";
    case ErrorCode::ProtectedByVtl1: return "ProtectedByVtl1";
    case ErrorCode::CrossVtlModification: return "CrossVtlModification";
    case ErrorCode::Vtl1ExecInjectionDenied: return "Vtl1ExecInjectionDenied";
    case ErrorCode::HvciWxViolation: return "HvciWxViolation";
    case ErrorCode::HvciExecLocked: return "HvciExecLocked";
    case ErrorCode::TlbFlushRequired: return "TlbFlushRequired";
    case ErrorCode::SignatureInvalid: return "SignatureInvalid";
    case ErrorCode::SignatureNotTrusted: return "SignatureNotTrusted";
    case ErrorCode::EntryNotWhitelisted: return "EntryNotWhitelisted";
    case ErrorCode::EntryMisaligned: return "EntryMisaligned";
    case ErrorCode::EntryNotExecutable: return "EntryNotExecutable";
    case ErrorCode::ProtectedRegisterDenied: return "ProtectedRegisterDenied";
    case ErrorCode::NoActiveVtlCall: return "NoActiveVtlCall";
    case ErrorCode::VtlCallAlreadyActive: return "VtlCallAlreadyActive";
    case ErrorCode::InvalidVtlReturn: return "InvalidVtlReturn";
    }
    return "Unknown";
}

class Status {
public:
    Status() : code_(ErrorCode::Ok) {}
    Status(ErrorCode code, std::string message)
        : code_(code), message_(std::move(message)) {}

    static Status success() { return Status{}; }
    static Status fail(ErrorCode code, std::string message) {
        return Status(code, std::move(message));
    }

    bool ok() const { return code_ == ErrorCode::Ok; }
    explicit operator bool() const { return ok(); }
    ErrorCode code() const { return code_; }
    const std::string& message() const { return message_; }

private:
    ErrorCode code_;
    std::string message_;
};

template <typename T>
class Result {
public:
    Result(T value) : status_(Status::success()), value_(std::move(value)) {}
    Result(Status status) : status_(std::move(status)) {}

    static Result<T> ok(T value) { return Result<T>(std::move(value)); }
    static Result<T> fail(Status status) { return Result<T>(std::move(status)); }

    bool ok() const { return status_.ok(); }
    explicit operator bool() const { return ok(); }
    const Status& status() const { return status_; }
    ErrorCode error() const { return status_.code(); }
    const std::string& message() const { return status_.message(); }

    const T& value() const { return value_; }
    T& value() { return value_; }
    const T* operator->() const { return &value_; }
    T* operator->() { return &value_; }

private:
    Status status_;
    T value_{};
};

} // namespace vtl
