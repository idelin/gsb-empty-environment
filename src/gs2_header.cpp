#include "gs2/gs2_header.hpp"

namespace gs2 {

namespace {

bool isHexDigit(char ch) noexcept {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
           (ch >= 'A' && ch <= 'F');
}

int hexValue(char ch) noexcept {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    return ch - 'A' + 10;
}

}  // namespace

Gs2Error unescapeAuthzid(std::string_view escaped, std::string& decoded) {
    if (escaped.empty()) {
        return Gs2Error::EmptyAuthzid;
    }

    std::string result;
    result.reserve(escaped.size());
    for (std::size_t i = 0; i < escaped.size(); ++i) {
        const char ch = escaped[i];
        if (ch == ',') {
            return Gs2Error::BareCommaInAuthzid;
        }
        if (ch == '=') {
            // A bare '=' is one that does not open a valid "=2C"/"=3D"
            // escape: truncated input or non-hexadecimal digits. A complete
            // hexadecimal pair with another value is an illegal escape.
            if (i + 2 > escaped.size() - 1) {
                return Gs2Error::BareEqualsInAuthzid;
            }
            const char hi = escaped[i + 1];
            const char lo = escaped[i + 2];
            if (!isHexDigit(hi) || !isHexDigit(lo)) {
                return Gs2Error::BareEqualsInAuthzid;
            }
            const unsigned char value =
                static_cast<unsigned char>((hexValue(hi) << 4) | hexValue(lo));
            if (value != 0x2C && value != 0x3D) {
                return Gs2Error::InvalidAuthzidEscape;
            }
            result.push_back(static_cast<char>(value));
            i += 2;
            continue;
        }
        result.push_back(ch);
    }

    decoded = std::move(result);
    return Gs2Error::Ok;
}

Gs2Error parseGs2Header(std::string_view message, Gs2Header& header) {
    if (message.empty()) {
        return Gs2Error::EmptyInput;
    }

    Gs2Header parsed;
    std::size_t pos = 0;

    // Optional non-standard frame flag, exactly the two bytes "F,".
    if (message[pos] == 'F') {
        if (message.size() < 2 || message[1] != ',') {
            return Gs2Error::UnsupportedFrameFlag;
        }
        parsed.frameFlag = true;
        pos = 2;
        if (pos >= message.size()) {
            return Gs2Error::Truncated;
        }
    }

    const char flag = message[pos];
    std::size_t comma = message.find(',', pos);
    if (comma == std::string_view::npos) {
        return Gs2Error::MissingCsv;
    }

    const std::string_view firstField = message.substr(pos, comma - pos);
    if (flag == 'n') {
        if (firstField != "n") {
            return Gs2Error::InvalidBindingFlag;
        }
        parsed.cbFlag = CbFlag::None;
    } else if (flag == 'y') {
        if (firstField != "y") {
            return Gs2Error::InvalidBindingFlag;
        }
        parsed.cbFlag = CbFlag::Supports;
    } else if (flag == 'p') {
        static constexpr std::string_view prefix = "p=";
        if (firstField.size() < prefix.size() ||
            firstField.substr(0, prefix.size()) != prefix) {
            return Gs2Error::InvalidBindingFlag;
        }
        const std::string_view cbName = firstField.substr(prefix.size());
        if (cbName.empty()) {
            return Gs2Error::EmptyChannelBindingName;
        }
        parsed.cbFlag = CbFlag::Required;
        parsed.cbName.assign(cbName.data(), cbName.size());
    } else {
        return Gs2Error::InvalidBindingFlag;
    }

    pos = comma + 1;
    if (pos >= message.size()) {
        return Gs2Error::Truncated;
    }

    // Optional "a=<authzid>" field terminated by the final header comma.
    const std::size_t finalComma = message.find(',', pos);
    if (finalComma == std::string_view::npos) {
        return Gs2Error::MissingCsv;
    }

    const std::string_view secondField = message.substr(pos, finalComma - pos);
    if (!secondField.empty()) {
        static constexpr std::string_view authzPrefix = "a=";
        if (secondField.size() < authzPrefix.size() ||
            secondField.substr(0, authzPrefix.size()) != authzPrefix) {
            return Gs2Error::InvalidAuthzid;
        }
        const std::string_view escapedAuthzid =
            secondField.substr(authzPrefix.size());
        Gs2Error error = unescapeAuthzid(escapedAuthzid, parsed.authzid);
        if (error != Gs2Error::Ok) {
            return error;
        }
        parsed.hasAuthzid = true;
    }

    parsed.headerLength = finalComma + 1;
    header = std::move(parsed);
    return Gs2Error::Ok;
}

}  // namespace gs2
