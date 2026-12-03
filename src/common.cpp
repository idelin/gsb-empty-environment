#include "eap_aka_prime/common.hpp"

#include <algorithm>
#include <cctype>

namespace eapaka {

const char* error_name(Error error) {
    switch (error) {
        case Error::Ok: return "Ok";
        case Error::InvalidArgument: return "InvalidArgument";
        case Error::CallbackFailed: return "CallbackFailed";
        case Error::MalformedFrame: return "MalformedFrame";
        case Error::EapLengthMismatch: return "EapLengthMismatch";
        case Error::UnsupportedEapType: return "UnsupportedEapType";
        case Error::ReservedNonZero: return "ReservedNonZero";
        case Error::UnsupportedSubtype: return "UnsupportedSubtype";
        case Error::TruncatedAttribute: return "TruncatedAttribute";
        case Error::InvalidAttributeLength: return "InvalidAttributeLength";
        case Error::NonZeroPadding: return "NonZeroPadding";
        case Error::DuplicateProtectedAttribute: return "DuplicateProtectedAttribute";
        case Error::MissingAttribute: return "MissingAttribute";
        case Error::UnexpectedAttribute: return "UnexpectedAttribute";
        case Error::InvalidKdfInput: return "InvalidKdfInput";
        case Error::KdfBidMismatch: return "KdfBidMismatch";
        case Error::KdfDowngrade: return "KdfDowngrade";
        case Error::DuplicateKdf: return "DuplicateKdf";
        case Error::UnsupportedKdf: return "UnsupportedKdf";
        case Error::InvalidAutnLength: return "InvalidAutnLength";
        case Error::AmfSeparationBitClear: return "AmfSeparationBitClear";
        case Error::InvalidSqn: return "InvalidSqn";
        case Error::SqnReplay: return "SqnReplay";
        case Error::SqnJumpTooLarge: return "SqnJumpTooLarge";
        case Error::ResyncLimitExceeded: return "ResyncLimitExceeded";
        case Error::InvalidAuts: return "InvalidAuts";
        case Error::AutsMacInvalid: return "AutsMacInvalid";
        case Error::MacMismatch: return "MacMismatch";
        case Error::ResMismatch: return "ResMismatch";
        case Error::InvalidState: return "InvalidState";
        case Error::PeerReject: return "PeerReject";
        case Error::PeerClientError: return "PeerClientError";
    }
    return "UnknownError";
}

std::string error_message(const Status& status) {
    if (status.detail.empty()) {
        return error_name(status.code);
    }
    return std::string(error_name(status.code)) + ": " + status.detail;
}

bool constant_time_equal(const Byte* left, const Byte* right, std::size_t length) {
    Byte difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference |= static_cast<Byte>(left[i] ^ right[i]);
    }
    return difference == 0;
}

bool all_zero(const Byte* p, std::size_t length) {
    Byte accumulator = 0;
    for (std::size_t i = 0; i < length; ++i) {
        accumulator |= p[i];
    }
    return accumulator == 0;
}

Bytes hex_decode(const std::string& text) {
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };

    Bytes result;
    result.reserve(text.size() / 2);
    for (std::size_t i = 0; i + 1 < text.size(); i += 2) {
        int high = nibble(text[i]);
        int low = nibble(text[i + 1]);
        if (high < 0 || low < 0) {
            return {};
        }
        result.push_back(static_cast<Byte>((high << 4) | low));
    }
    return result;
}

std::string hex_encode(ByteView value) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(value.size * 2);
    for (std::size_t i = 0; i < value.size; ++i) {
        result[i * 2] = digits[value.data[i] >> 4];
        result[i * 2 + 1] = digits[value.data[i] & 0x0f];
    }
    return result;
}

Bytes as_bytes(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

}  // namespace eapaka
