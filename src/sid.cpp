#include "gsb/pkinit/sid.hpp"

#include <algorithm>
#include <cctype>
#include <limits>
#include <sstream>

namespace gsb::pkinit {

namespace {

std::string trimCopy(const std::string& text) {
    std::size_t begin = 0;
    while (begin < text.size() &&
           std::isspace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return text.substr(begin, end - begin);
}

bool parseDecimalArc(const std::string& token, std::uint64_t& value,
                     std::uint64_t maxValue) {
    if (token.empty()) {
        return false;
    }
    value = 0;
    for (char ch : token) {
        if (!std::isdigit(static_cast<unsigned char>(ch))) {
            return false;
        }
        value = value * 10ULL + static_cast<std::uint64_t>(ch - '0');
        if (value > maxValue) {
            return false;
        }
    }
    return true;
}

}  // namespace

std::string sidToCanonical(const Sid& sid) {
    std::ostringstream out;
    out << "S-" << static_cast<unsigned>(sid.revision) << '-' << sid.authority;
    for (std::uint32_t sub : sid.sub_authorities) {
        out << '-' << sub;
    }
    return out.str();
}

std::optional<Sid> parseSidBinary(der::ByteView bytes) {
    // SID wire layout: Revision(1) + SubAuthorityCount(1) +
    // IdentifierAuthority(6, big-endian) + SubAuthority[count] (4 bytes each,
    // little-endian).
    if (bytes.size() < 8) {
        return std::nullopt;
    }
    const std::uint8_t revision = bytes[0];
    const std::uint8_t count = bytes[1];
    if (revision != 1 || count == 0 || count > 15) {
        return std::nullopt;
    }
    const std::size_t expectedSize = 8U + static_cast<std::size_t>(count) * 4U;
    if (bytes.size() != expectedSize) {
        return std::nullopt;
    }
    std::uint64_t authority = 0;
    for (std::size_t i = 2; i < 8; ++i) {
        authority = (authority << 8) | static_cast<std::uint64_t>(bytes[i]);
    }
    Sid sid;
    sid.revision = revision;
    sid.authority = authority;
    sid.sub_authorities.reserve(count);
    for (std::uint8_t i = 0; i < count; ++i) {
        const std::size_t offset = 8U + static_cast<std::size_t>(i) * 4U;
        const std::uint32_t sub =
            static_cast<std::uint32_t>(bytes[offset]) |
            (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
            (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
            (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
        sid.sub_authorities.push_back(sub);
    }
    sid.canonical = sidToCanonical(sid);
    return sid;
}

std::optional<Sid> parseSidString(const std::string& rawText) {
    const std::string text = trimCopy(rawText);
    if (text.size() < 4) {
        return std::nullopt;
    }
    if (!(text[0] == 'S' || text[0] == 's') || text[1] != '-') {
        return std::nullopt;
    }
    std::vector<std::string> parts;
    std::size_t start = 2;
    while (true) {
        const std::size_t dash = text.find('-', start);
        if (dash == std::string::npos) {
            parts.push_back(text.substr(start));
            break;
        }
        parts.push_back(text.substr(start, dash - start));
        start = dash + 1;
    }
    // parts[0] = revision, parts[1] = authority, remaining = sub-authorities.
    if (parts.size() < 3) {
        return std::nullopt;
    }
    std::uint64_t revisionValue = 0;
    if (!parseDecimalArc(parts[0], revisionValue, 255) || revisionValue != 1) {
        return std::nullopt;
    }
    std::uint64_t authority = 0;
    const std::string& authorityToken = parts[1];
    if (authorityToken.size() > 2 && authorityToken[0] == '0' &&
        (authorityToken[1] == 'x' || authorityToken[1] == 'X')) {
        for (std::size_t i = 2; i < authorityToken.size(); ++i) {
            const char ch = authorityToken[i];
            unsigned digit = 0;
            if (ch >= '0' && ch <= '9') {
                digit = static_cast<unsigned>(ch - '0');
            } else if (ch >= 'a' && ch <= 'f') {
                digit = static_cast<unsigned>(ch - 'a' + 10);
            } else if (ch >= 'A' && ch <= 'F') {
                digit = static_cast<unsigned>(ch - 'A' + 10);
            } else {
                return std::nullopt;
            }
            authority = (authority << 4) | digit;
            if (authority > 0xFFFFFFFFFFFFULL) {
                return std::nullopt;
            }
        }
    } else if (!parseDecimalArc(authorityToken, authority, 0xFFFFFFFFFFFFULL)) {
        return std::nullopt;
    }
    Sid sid;
    sid.revision = 1;
    sid.authority = authority;
    sid.sub_authorities.reserve(parts.size() - 2);
    for (std::size_t i = 2; i < parts.size(); ++i) {
        std::uint64_t sub = 0;
        if (!parseDecimalArc(parts[i], sub,
                             static_cast<std::uint64_t>(
                                 std::numeric_limits<std::uint32_t>::max()))) {
            return std::nullopt;
        }
        sid.sub_authorities.push_back(static_cast<std::uint32_t>(sub));
    }
    if (sid.sub_authorities.empty() || sid.sub_authorities.size() > 15) {
        return std::nullopt;
    }
    sid.canonical = sidToCanonical(sid);
    return sid;
}

std::optional<der::Bytes> sidStringToBinary(const std::string& text) {
    std::optional<Sid> sid = parseSidString(text);
    if (!sid.has_value()) {
        return std::nullopt;
    }
    der::Bytes binary;
    binary.reserve(8U + sid->sub_authorities.size() * 4U);
    binary.push_back(sid->revision);
    binary.push_back(static_cast<std::uint8_t>(sid->sub_authorities.size()));
    for (int i = 5; i >= 0; --i) {
        binary.push_back(
            static_cast<std::uint8_t>((sid->authority >> (static_cast<unsigned>(i) * 8U)) & 0xFFU));
    }
    for (std::uint32_t sub : sid->sub_authorities) {
        binary.push_back(static_cast<std::uint8_t>(sub & 0xFFU));
        binary.push_back(static_cast<std::uint8_t>((sub >> 8) & 0xFFU));
        binary.push_back(static_cast<std::uint8_t>((sub >> 16) & 0xFFU));
        binary.push_back(static_cast<std::uint8_t>((sub >> 24) & 0xFFU));
    }
    return binary;
}

std::string canonicalSidOrRaw(const std::string& text) {
    if (auto sid = parseSidString(text)) {
        return sid->canonical;
    }
    return trimCopy(text);
}

bool sameSidString(const std::string& a, const std::string& b) {
    std::optional<Sid> sidA = parseSidString(a);
    std::optional<Sid> sidB = parseSidString(b);
    if (!sidA.has_value() || !sidB.has_value()) {
        return false;
    }
    return sidA->canonical == sidB->canonical;
}

std::string sidBinaryToCanonical(der::ByteView bytes) {
    if (auto sid = parseSidBinary(bytes)) {
        return sid->canonical;
    }
    return {};
}

}  // namespace gsb::pkinit
