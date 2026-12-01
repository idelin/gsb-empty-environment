#include "sbc/common.hpp"

#include <cctype>
#include <cstdint>

namespace sbc {

void addFinding(std::vector<Finding>& out, std::string code, std::string message,
                Severity severity, std::string header, std::size_t offset) {
    out.push_back(Finding{std::move(code), std::move(message), severity,
                          std::move(header), offset});
}

bool hasError(const std::vector<Finding>& findings) {
    for (const Finding& f : findings) {
        if (f.isError()) {
            return true;
        }
    }
    return false;
}

const Finding* findCode(const std::vector<Finding>& findings, std::string_view code) {
    for (const Finding& f : findings) {
        if (f.code == code) {
            return &f;
        }
    }
    return nullptr;
}

std::string toLowerAscii(std::string_view text) {
    std::string result(text);
    for (char& c : result) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c + ('a' - 'A'));
        }
    }
    return result;
}

bool iequalsAscii(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') {
            ca = static_cast<char>(ca + ('a' - 'A'));
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = static_cast<char>(cb + ('a' - 'A'));
        }
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

bool startsWithAscii(std::string_view text, std::string_view prefix) {
    if (text.size() < prefix.size()) {
        return false;
    }
    return iequalsAscii(text.substr(0, prefix.size()), prefix);
}

bool endsWithAscii(std::string_view text, std::string_view suffix) {
    if (text.size() < suffix.size()) {
        return false;
    }
    return iequalsAscii(text.substr(text.size() - suffix.size()), suffix);
}

bool isWsp(char c) {
    return c == ' ' || c == '\t';
}

std::string trimLeftOws(std::string_view text) {
    std::size_t begin = 0;
    while (begin < text.size() && isWsp(text[begin])) {
        ++begin;
    }
    return std::string(text.substr(begin));
}

std::string trimOws(std::string_view text) {
    std::size_t begin = 0;
    while (begin < text.size() && isWsp(text[begin])) {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin && isWsp(text[end - 1])) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

bool isControlChar(char c) {
    const unsigned char uc = static_cast<unsigned char>(c);
    return uc < 0x20 || uc == 0x7F;
}

bool isTokenChar(char c) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9')) {
        return true;
    }
    switch (c) {
        case '!': case '#': case '$': case '%': case '&': case '\'':
        case '*': case '+': case '-': case '.': case '^': case '_':
        case '`': case '|': case '~':
            return true;
        default:
            return false;
    }
}

bool isHexDigit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F');
}

bool parseDecimalU(std::string_view text, unsigned long long& value) {
    if (text.empty()) {
        return false;
    }
    unsigned long long result = 0;
    for (char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
        const unsigned int digit = static_cast<unsigned int>(c - '0');
        if (result > (UINT64_MAX - digit) / 10ULL) {
            return false;
        }
        result = result * 10ULL + static_cast<unsigned long long>(digit);
    }
    value = result;
    return true;
}

bool parseIpv4Literal(std::string_view host, int octets[4]) {
    std::size_t partStart = 0;
    int octetIndex = 0;
    for (std::size_t i = 0; i <= host.size(); ++i) {
        if (i == host.size() || host[i] == '.') {
            if (octetIndex >= 4) {
                return false;
            }
            std::string_view part = host.substr(partStart, i - partStart);
            if (part.empty() || part.size() > 3) {
                return false;
            }
            if (part.size() > 1 && part[0] == '0') {
                return false; // reject octal-style leading zero ambiguity
            }
            int value = 0;
            for (char c : part) {
                if (c < '0' || c > '9') {
                    return false;
                }
                value = value * 10 + (c - '0');
            }
            if (value > 255) {
                return false;
            }
            octets[octetIndex] = value;
            ++octetIndex;
            partStart = i + 1;
        }
    }
    return octetIndex == 4;
}

bool isReservedIpv4(int a, int b, int c, int d) {
    (void)c;
    (void)d;
    if (a == 0) {
        return true; // 0.0.0.0/8 "this network"
    }
    if (a == 10) {
        return true; // RFC 1918
    }
    if (a == 127) {
        return true; // loopback
    }
    if (a == 100 && (b & 0xC0) == 64) {
        return true; // CGNAT 100.64.0.0/10
    }
    if (a == 169 && b == 254) {
        return true; // link-local
    }
    if (a == 172 && b >= 16 && b <= 31) {
        return true; // RFC 1918
    }
    if (a == 192 && b == 0 && c == 2) {
        return true; // TEST-NET-1
    }
    if (a == 192 && b == 168) {
        return true; // RFC 1918
    }
    if (a == 198 && b == 51 && c == 100) {
        return true; // TEST-NET-2
    }
    if (a == 198 && (b == 18 || b == 19)) {
        return true; // benchmarking 198.18.0.0/15
    }
    if (a == 203 && b == 0 && c == 113) {
        return true; // TEST-NET-3
    }
    if (a >= 224) {
        return true; // multicast 224/4 and reserved 240/4 + broadcast
    }
    return false;
}

namespace {

int hexValue(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

bool parseIpv6Groups(std::string_view part, std::vector<int>& groups) {
    if (part.empty()) {
        return true;
    }
    std::size_t start = 0;
    for (std::size_t i = 0; i <= part.size(); ++i) {
        if (i == part.size() || part[i] == ':') {
            std::string_view token = part.substr(start, i - start);
            if (token.empty() || token.size() > 4) {
                return false;
            }
            int value = 0;
            for (char c : token) {
                const int digit = hexValue(c);
                if (digit < 0) {
                    return false;
                }
                value = value * 16 + digit;
            }
            groups.push_back(value);
            start = i + 1;
        }
    }
    return true;
}

bool isReservedIpv6(std::string_view host) {
    std::string text = toLowerAscii(host);

    // Embedded IPv4 (e.g. ::ffff:192.168.0.1 or 64:ff9b::10.0.0.1).
    const std::size_t lastDot = text.rfind('.');
    if (lastDot != std::string::npos) {
        const std::size_t lastColon = text.rfind(':');
        if (lastColon != std::string::npos && lastDot > lastColon) {
            std::string v4 = text.substr(lastColon + 1);
            int octets[4] = {0, 0, 0, 0};
            if (parseIpv4Literal(v4, octets)) {
                return isReservedIpv4(octets[0], octets[1], octets[2], octets[3]);
            }
        }
    }

    const std::size_t dblColon = text.find("::");
    std::string left;
    std::string right;
    if (dblColon != std::string::npos) {
        if (text.find("::", dblColon + 2) != std::string::npos) {
            return false; // more than one "::"
        }
        left = text.substr(0, dblColon);
        right = text.substr(dblColon + 2);
    } else {
        left = text;
    }

    std::vector<int> groups;
    if (!parseIpv6Groups(left, groups)) {
        return false;
    }
    if (!parseIpv6Groups(right, groups)) {
        return false;
    }
    const std::size_t total = groups.size();

    if (dblColon != std::string::npos) {
        if (total >= 8) {
            return false;
        }
    } else if (total != 8) {
        return false;
    }

    if (total == 0) {
        return true; // "::" unspecified
    }

    if (total == 8 && groups[0] == 0 && groups[1] == 0 && groups[2] == 0 &&
        groups[3] == 0 && groups[4] == 0 && groups[5] == 0 && groups[6] == 0 &&
        groups[7] == 1) {
        return true; // ::1 loopback
    }

    const int first = groups[0];
    if ((first & 0xFF00) == 0xFF00) {
        return true; // ff00::/8 multicast
    }
    if ((first & 0xFE00) == 0xFC00) {
        return true; // fc00::/7 unique local
    }
    if ((first & 0xFFC0) == 0xFE80) {
        return true; // fe80::/10 link-local
    }
    if (total >= 2 && first == 0x2001 && groups[1] == 0x0DB8) {
        return true; // 2001:db8::/32 documentation
    }
    return false;
}

} // namespace

bool isReservedHost(std::string_view host) {
    std::string trimmed = trimOws(host);
    if (trimmed.empty()) {
        return false;
    }

    if (trimmed.size() >= 2 && trimmed.front() == '[' && trimmed.back() == ']') {
        return isReservedIpv6(std::string_view(trimmed.substr(1, trimmed.size() - 2)));
    }

    if (trimmed.find(':') != std::string::npos) {
        return isReservedIpv6(trimmed);
    }

    int octets[4] = {0, 0, 0, 0};
    if (parseIpv4Literal(trimmed, octets)) {
        return isReservedIpv4(octets[0], octets[1], octets[2], octets[3]);
    }

    const std::string lower = toLowerAscii(trimmed);
    if (lower == "localhost" || endsWithAscii(lower, ".localhost") ||
        endsWithAscii(lower, ".local")) {
        return true;
    }
    return false;
}

std::string normalizeHexDigest(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        if (c == ':' || c == ' ' || c == '\t') {
            continue;
        }
        if (c >= 'A' && c <= 'F') {
            c = static_cast<char>(c + ('a' - 'A'));
        }
        out.push_back(c);
    }
    return out;
}

} // namespace sbc
