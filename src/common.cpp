#include "te_integrity/common.hpp"

namespace te_integrity {

const char* to_string(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::Ok:
        return "OK";
    case ErrorCode::InvalidArgument:
        return "INVALID_ARGUMENT";
    case ErrorCode::InvalidTrustedRoot:
        return "INVALID_TRUSTED_ROOT";
    case ErrorCode::PathNotAbsolute:
        return "PATH_NOT_ABSOLUTE";
    case ErrorCode::PathNotCanonical:
        return "PATH_NOT_CANONICAL";
    case ErrorCode::PathEscape:
        return "PATH_ESCAPE";
    case ErrorCode::SymlinkDetected:
        return "SYMLINK_DETECTED";
    case ErrorCode::FileNotFound:
        return "FILE_NOT_FOUND";
    case ErrorCode::NotRegularFile:
        return "NOT_REGULAR_FILE";
    case ErrorCode::DuplicatePath:
        return "DUPLICATE_PATH";
    case ErrorCode::InvalidField:
        return "INVALID_FIELD";
    case ErrorCode::InvalidMode:
        return "INVALID_MODE";
    case ErrorCode::InvalidDigest:
        return "INVALID_DIGEST";
    case ErrorCode::SignatureMissing:
        return "SIGNATURE_MISSING";
    case ErrorCode::SignatureRejected:
        return "SIGNATURE_REJECTED";
    case ErrorCode::Untrusted:
        return "UNTRUSTED";
    case ErrorCode::PolicyLocked:
        return "POLICY_LOCKED";
    case ErrorCode::NotInTsd:
        return "NOT_IN_TSD";
    case ErrorCode::MetadataUnavailable:
        return "METADATA_UNAVAILABLE";
    case ErrorCode::MetadataMismatch:
        return "METADATA_MISMATCH";
    case ErrorCode::DigestMismatch:
        return "DIGEST_MISMATCH";
    case ErrorCode::SuidMismatch:
        return "SUID_MISMATCH";
    case ErrorCode::CheckFailed:
        return "CHECK_FAILED";
    case ErrorCode::CheckDisabled:
        return "CHECK_DISABLED";
    case ErrorCode::IoError:
        return "IO_ERROR";
    }
    return "UNKNOWN";
}

std::string to_string(const Status& status) {
    std::string output = to_string(status.code);
    if (!status.message.empty()) {
        output += ": ";
        output += status.message;
    }
    if (status.line != 0) {
        output += " (line " + std::to_string(status.line) + ")";
    }
    return output;
}

}
