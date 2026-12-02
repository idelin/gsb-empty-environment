#include "dlms/common.hpp"
#include "dlms/error.hpp"

#include <cctype>

namespace dlms {

std::string hex_encode(ByteView bytes, bool uppercase) {
    static const char* kDigitsUpper = "0123456789ABCDEF";
    static const char* kDigitsLower = "0123456789abcdef";
    const char* digits = uppercase ? kDigitsUpper : kDigitsLower;
    std::string out;
    out.resize(bytes.size() * 2);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        std::uint8_t value = bytes[i];
        out[i * 2] = digits[(value >> 4) & 0x0F];
        out[i * 2 + 1] = digits[value & 0x0F];
    }
    return out;
}

std::string hex_encode(const Bytes& bytes, bool uppercase) {
    return hex_encode(ByteView(bytes), uppercase);
}

namespace {

int hex_nibble(char c) {
    unsigned char uc = static_cast<unsigned char>(c);
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    (void)uc;
    return -1;
}

}  // namespace

bool hex_decode(const std::string& text, Bytes& out) {
    std::string cleaned;
    cleaned.reserve(text.size());
    for (char c : text) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ':') continue;
        cleaned.push_back(c);
    }
    if (cleaned.size() >= 2 && cleaned[0] == '0' &&
        (cleaned[1] == 'x' || cleaned[1] == 'X')) {
        cleaned.erase(0, 2);
    }
    if (cleaned.size() % 2 != 0) return false;

    Bytes result;
    result.reserve(cleaned.size() / 2);
    for (std::size_t i = 0; i < cleaned.size(); i += 2) {
        int high = hex_nibble(cleaned[i]);
        int low = hex_nibble(cleaned[i + 1]);
        if (high < 0 || low < 0) return false;
        result.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    out = std::move(result);
    return true;
}

Bytes hex_decode_or_empty(const std::string& text) {
    Bytes out;
    hex_decode(text, out);
    return out;
}

const char* error_code_name(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::MalformedApdu: return "MalformedApdu";
        case ErrorCode::Truncated: return "Truncated";
        case ErrorCode::BadTag: return "BadTag";
        case ErrorCode::NonCanonicalLength: return "NonCanonicalLength";
        case ErrorCode::IndefiniteLength: return "IndefiniteLength";
        case ErrorCode::LengthOverflow: return "LengthOverflow";
        case ErrorCode::InvalidOid: return "InvalidOid";
        case ErrorCode::NonCanonicalOid: return "NonCanonicalOid";
        case ErrorCode::MissingField: return "MissingField";
        case ErrorCode::BadAxdr: return "BadAxdr";
        case ErrorCode::BadApplicationContext: return "BadApplicationContext";
        case ErrorCode::PlaintextContextDowngrade: return "PlaintextContextDowngrade";
        case ErrorCode::UnsupportedMechanism: return "UnsupportedMechanism";
        case ErrorCode::BadAssociationResult: return "BadAssociationResult";
        case ErrorCode::BadSystemTitle: return "BadSystemTitle";
        case ErrorCode::BadSystemTitleLength: return "BadSystemTitleLength";
        case ErrorCode::WeakChallenge: return "WeakChallenge";
        case ErrorCode::ChallengeTooLong: return "ChallengeTooLong";
        case ErrorCode::EqualChallenges: return "EqualChallenges";
        case ErrorCode::TitleMismatch: return "TitleMismatch";
        case ErrorCode::BadFrameTag: return "BadFrameTag";
        case ErrorCode::BadSecurityControl: return "BadSecurityControl";
        case ErrorCode::UnsupportedSecuritySuite: return "UnsupportedSecuritySuite";
        case ErrorCode::SecurityDowngrade: return "SecurityDowngrade";
        case ErrorCode::BadTagLength: return "BadTagLength";
        case ErrorCode::MissingCryptoCallback: return "MissingCryptoCallback";
        case ErrorCode::CryptoVerifyFailed: return "CryptoVerifyFailed";
        case ErrorCode::ChallengeTagMismatch: return "ChallengeTagMismatch";
        case ErrorCode::TokenBindingMismatch: return "TokenBindingMismatch";
        case ErrorCode::IcDuplicate: return "IcDuplicate";
        case ErrorCode::IcRollback: return "IcRollback";
        case ErrorCode::IcSaturation: return "IcSaturation";
        case ErrorCode::PersistenceError: return "PersistenceError";
        case ErrorCode::UnexpectedPhase: return "UnexpectedPhase";
        case ErrorCode::AuthIncomplete: return "AuthIncomplete";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
        case ErrorCode::InternalError: return "InternalError";
    }
    return "Unknown";
}

}  // namespace dlms
