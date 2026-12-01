#include "gsb/common.h"

namespace gsb {

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::NeedMoreData: return "NeedMoreData";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
        case ErrorCode::MalformedRtsp: return "MalformedRtsp";
        case ErrorCode::HeaderTooLarge: return "HeaderTooLarge";
        case ErrorCode::DuplicateContentLength: return "DuplicateContentLength";
        case ErrorCode::HeaderInjection: return "HeaderInjection";
        case ErrorCode::PathTraversal: return "PathTraversal";
        case ErrorCode::ChannelNotRegistered: return "ChannelNotRegistered";
        case ErrorCode::FrameTooLarge: return "FrameTooLarge";
        case ErrorCode::TruncatedFrame: return "TruncatedFrame";
        case ErrorCode::BadRtpHeader: return "BadRtpHeader";
        case ErrorCode::SrtpLayoutOutOfBounds: return "SrtpLayoutOutOfBounds";
        case ErrorCode::AuthTagTooShort: return "AuthTagTooShort";
        case ErrorCode::AuthMismatch: return "AuthMismatch";
        case ErrorCode::SrtpReplay: return "SrtpReplay";
        case ErrorCode::SrtpIndexStale: return "SrtpIndexStale";
        case ErrorCode::RocDesync: return "RocDesync";
        case ErrorCode::SrtcpPlaintext: return "SrtcpPlaintext";
        case ErrorCode::SrtcpIndexReplay: return "SrtcpIndexReplay";
        case ErrorCode::SrtcpIndexStale: return "SrtcpIndexStale";
        case ErrorCode::CryptoError: return "CryptoError";
    }
    return "Unknown";
}

bool constant_time_equal(const std::uint8_t* left,
                        const std::uint8_t* right,
                        std::size_t length) noexcept {
    if (left == nullptr || right == nullptr) {
        return false;
    }

    volatile std::uint8_t difference = 0;
    for (std::size_t index = 0; index < length; ++index) {
        difference = static_cast<std::uint8_t>(difference |
                                                static_cast<std::uint8_t>(left[index] ^ right[index]));
    }
    return difference == 0;
}

}  // namespace gsb
