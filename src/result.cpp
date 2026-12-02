#include "pivguard/result.hpp"

#include <ctime>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace pivguard {

const char* errorCodeName(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::BerTruncated: return "BerTruncated";
        case ErrorCode::BerInvalidTag: return "BerInvalidTag";
        case ErrorCode::BerNonMinimalLength: return "BerNonMinimalLength";
        case ErrorCode::BerIndefiniteLength: return "BerIndefiniteLength";
        case ErrorCode::BerLengthOverflow: return "BerLengthOverflow";
        case ErrorCode::BerTrailingBytes: return "BerTrailingBytes";
        case ErrorCode::BerDuplicateTag: return "BerDuplicateTag";
        case ErrorCode::BerUnexpectedTag: return "BerUnexpectedTag";
        case ErrorCode::BerMissingTag: return "BerMissingTag";
        case ErrorCode::BerInvalidValue: return "BerInvalidValue";
        case ErrorCode::FascnLength: return "FascnLength";
        case ErrorCode::FascnParity: return "FascnParity";
        case ErrorCode::FascnStartSentinel: return "FascnStartSentinel";
        case ErrorCode::FascnEndSentinel: return "FascnEndSentinel";
        case ErrorCode::FascnSeparator: return "FascnSeparator";
        case ErrorCode::FascnLrc: return "FascnLrc";
        case ErrorCode::FascnDigit: return "FascnDigit";
        case ErrorCode::ChuidNotContainer: return "ChuidNotContainer";
        case ErrorCode::ChuidMissingFascn: return "ChuidMissingFascn";
        case ErrorCode::ChuidMissingGuid: return "ChuidMissingGuid";
        case ErrorCode::ChuidMissingExpiry: return "ChuidMissingExpiry";
        case ErrorCode::ChuidMissingSignature: return "ChuidMissingSignature";
        case ErrorCode::ChuidDuplicateField: return "ChuidDuplicateField";
        case ErrorCode::ChuidFieldOrder: return "ChuidFieldOrder";
        case ErrorCode::ChuidBadExpiry: return "ChuidBadExpiry";
        case ErrorCode::ChuidExpired: return "ChuidExpired";
        case ErrorCode::SignatureCallbackMissing: return "SignatureCallbackMissing";
        case ErrorCode::SignatureRejected: return "SignatureRejected";
        case ErrorCode::ApduTooShort: return "ApduTooShort";
        case ErrorCode::ApduStatusWord: return "ApduStatusWord";
        case ErrorCode::SessionNotSelected: return "SessionNotSelected";
        case ErrorCode::SessionOrderViolation: return "SessionOrderViolation";
        case ErrorCode::SessionPinNotVerified: return "SessionPinNotVerified";
        case ErrorCode::SessionPinLocked: return "SessionPinLocked";
        case ErrorCode::SessionGaPending: return "SessionGaPending";
        case ErrorCode::SessionNoPendingGa: return "SessionNoPendingGa";
        case ErrorCode::GaTemplateMalformed: return "GaTemplateMalformed";
        case ErrorCode::GaDuplicateSubtag: return "GaDuplicateSubtag";
        case ErrorCode::GaMissingChallenge: return "GaMissingChallenge";
        case ErrorCode::GaMissingWitness: return "GaMissingWitness";
        case ErrorCode::GaMissingResponse: return "GaMissingResponse";
        case ErrorCode::GaTranscriptMismatch: return "GaTranscriptMismatch";
        case ErrorCode::CryptoCallbackMissing: return "CryptoCallbackMissing";
        case ErrorCode::UnknownKeyReference: return "UnknownKeyReference";
        case ErrorCode::UnknownAlgorithm: return "UnknownAlgorithm";
        case ErrorCode::SlotAlgorithmMismatch: return "SlotAlgorithmMismatch";
        case ErrorCode::SlotPinRequired: return "SlotPinRequired";
        case ErrorCode::SlotImpersonation: return "SlotImpersonation";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
        case ErrorCode::InternalError: return "InternalError";
    }
    return "UnknownErrorCode";
}

VerifyResult VerifyResult::success(std::string reason) {
    VerifyResult result;
    result.code = ErrorCode::Ok;
    result.reason = std::move(reason);
    return result;
}

VerifyResult VerifyResult::failure(ErrorCode code, std::string reason,
                                   std::string detail) {
    VerifyResult result;
    result.code = code;
    result.reason = std::move(reason);
    result.detail = std::move(detail);
    return result;
}

std::string VerifyResult::toString() const {
    if (ok()) {
        return reason.empty() ? "OK" : ("OK: " + reason);
    }
    std::ostringstream out;
    out << errorCodeName(code);
    if (!reason.empty()) {
        out << ": " << reason;
    }
    if (!detail.empty()) {
        out << " [" << detail << ']';
    }
    return out.str();
}

std::uint32_t systemTodayYyyymmdd() {
    std::time_t now = std::time(nullptr);
    std::tm calendar{};
#if defined(_WIN32)
    localtime_s(&calendar, &now);
#else
    localtime_r(&now, &calendar);
#endif
    return static_cast<std::uint32_t>(calendar.tm_year + 1900) * 10000u +
           static_cast<std::uint32_t>(calendar.tm_mon + 1) * 100u +
           static_cast<std::uint32_t>(calendar.tm_mday);
}

namespace {

bool isLeapYear(std::uint32_t year) {
    return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
}

int daysInMonth(std::uint32_t year, std::uint32_t month) {
    static const int kDays[] = {31, 28, 31, 30, 31, 30,
                                 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) {
        return 0;
    }
    int days = kDays[month - 1];
    if (month == 2 && isLeapYear(year)) {
        ++days;
    }
    return days;
}

int hexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::uint32_t digitsToUint(const std::string& digits) {
    std::uint32_t value = 0;
    for (char c : digits) {
        value = value * 10u + static_cast<std::uint32_t>(c - '0');
    }
    return value;
}

}  // namespace

bool parseYyyymmdd(const std::string& text, std::uint32_t& yyyymmdd) {
    if (text.size() != 8) {
        return false;
    }
    for (char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    const std::uint32_t year = digitsToUint(text.substr(0, 4));
    const std::uint32_t month = digitsToUint(text.substr(4, 2));
    const std::uint32_t day = digitsToUint(text.substr(6, 2));
    if (year < 1900 || year > 2999) {
        return false;
    }
    if (day == 0 || static_cast<int>(day) > daysInMonth(year, month)) {
        return false;
    }
    yyyymmdd = year * 10000u + month * 100u + day;
    return true;
}

bool isExpired(std::uint32_t expiryYyyymmdd, std::uint32_t todayYyyymmdd) {
    // The expiration date is the last day the credential is valid; expiry on
    // the same calendar day as "today" is still accepted.
    return todayYyyymmdd > expiryYyyymmdd;
}

std::string toHex(const Byte* data, std::size_t length) {
    static const char kDigits[] = "0123456789ABCDEF";
    std::string out;
    out.resize(length * 2);
    for (std::size_t i = 0; i < length; ++i) {
        out[i * 2] = kDigits[(data[i] >> 4) & 0x0F];
        out[i * 2 + 1] = kDigits[data[i] & 0x0F];
    }
    return out;
}

std::string toHex(const Bytes& data) {
    return toHex(data.data(), data.size());
}

Bytes bytesFromHex(const std::string& hex) {
    if (hex.size() % 2 != 0) {
        throw std::invalid_argument("hex string has odd length");
    }
    Bytes out;
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        const int high = hexNibble(hex[i]);
        const int low = hexNibble(hex[i + 1]);
        if (high < 0 || low < 0) {
            throw std::invalid_argument("hex string contains a non-hex character");
        }
        out.push_back(static_cast<Byte>((high << 4) | low));
    }
    return out;
}

}  // namespace pivguard
