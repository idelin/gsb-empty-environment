#include "mpgre/prefix.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mpgre {

namespace {

bool parseDecimalValue(const std::string& part, unsigned maxValue, unsigned& value) {
    if (part.empty() || part.size() > 3U) {
        return false;
    }
    unsigned result = 0;
    for (char character : part) {
        if (character < '0' || character > '9') {
            return false;
        }
        result = result * 10U + static_cast<unsigned>(character - '0');
        if (result > maxValue) {
            return false;
        }
    }
    value = result;
    return true;
}

bool parseHexGroup(const std::string& token, std::uint16_t& group) {
    if (token.empty() || token.size() > 4U) {
        return false;
    }
    unsigned value = 0;
    for (char character : token) {
        int digit = -1;
        if (character >= '0' && character <= '9') {
            digit = character - '0';
        } else if (character >= 'a' && character <= 'f') {
            digit = character - 'a' + 10;
        } else if (character >= 'A' && character <= 'F') {
            digit = character - 'A' + 10;
        }
        if (digit < 0) {
            return false;
        }
        value = (value << 4) | static_cast<unsigned>(digit);
    }
    group = static_cast<std::uint16_t>(value);
    return true;
}

// Splits a colon-separated hex group sequence. An empty string yields no
// groups (used for the empty side of "::").
bool splitHexGroups(const std::string& sequence, std::vector<std::uint16_t>& groups) {
    groups.clear();
    if (sequence.empty()) {
        return true;
    }
    std::size_t start = 0;
    while (true) {
        const std::size_t colon = sequence.find(':', start);
        const std::string token = (colon == std::string::npos)
                                      ? sequence.substr(start)
                                      : sequence.substr(start, colon - start);
        std::uint16_t group = 0;
        if (!parseHexGroup(token, group)) {
            return false;
        }
        groups.push_back(group);
        if (colon == std::string::npos) {
            break;
        }
        start = colon + 1;
        if (start >= sequence.size()) {
            return false; // trailing colon is only valid as part of "::"
        }
    }
    return true;
}

} // namespace

bool parseIpv4Address(const std::string& text, std::uint32_t& address) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t dot = text.find('.', start);
        if (dot == std::string::npos) {
            parts.push_back(text.substr(start));
            break;
        }
        parts.push_back(text.substr(start, dot - start));
        start = dot + 1;
    }
    if (parts.size() != 4U) {
        return false;
    }

    std::uint32_t result = 0;
    for (const std::string& part : parts) {
        unsigned octet = 0;
        if (!parseDecimalValue(part, 255U, octet)) {
            return false;
        }
        result = (result << 8) | static_cast<std::uint32_t>(octet);
    }
    address = result;
    return true;
}

bool parseIpv6Address(const std::string& text,
                      std::array<std::uint8_t, 16>& address) {
    std::string core = text;
    std::vector<std::uint16_t> trailingV4Groups;

    // Support the optional trailing dotted-quad (e.g. ::ffff:192.0.2.1).
    const std::size_t lastColon = core.rfind(':');
    if (lastColon != std::string::npos &&
        core.substr(lastColon + 1).find('.') != std::string::npos) {
        std::uint32_t v4 = 0;
        if (!parseIpv4Address(core.substr(lastColon + 1), v4)) {
            return false;
        }
        core = core.substr(0, lastColon);
        trailingV4Groups.push_back(static_cast<std::uint16_t>((v4 >> 16) & 0xFFFFU));
        trailingV4Groups.push_back(static_cast<std::uint16_t>(v4 & 0xFFFFU));
    }

    std::vector<std::uint16_t> leftGroups;
    std::vector<std::uint16_t> rightGroups;
    const std::size_t doubleColon = core.find("::");

    if (doubleColon != std::string::npos) {
        if (core.find("::", doubleColon + 2) != std::string::npos) {
            return false;
        }
        if (!splitHexGroups(core.substr(0, doubleColon), leftGroups) ||
            !splitHexGroups(core.substr(doubleColon + 2), rightGroups)) {
            return false;
        }
    } else {
        if (!splitHexGroups(core, leftGroups)) {
            return false;
        }
        if (!rightGroups.empty() || !trailingV4Groups.empty()) {
            return false;
        }
        if (leftGroups.size() != 8U) {
            return false;
        }
    }

    const std::size_t explicitCount =
        leftGroups.size() + rightGroups.size() + trailingV4Groups.size();
    if (explicitCount > 8U) {
        return false;
    }
    const std::size_t zeroCount = (doubleColon != std::string::npos)
                                      ? (8U - explicitCount)
                                      : 0U;
    if (doubleColon == std::string::npos && explicitCount != 8U) {
        return false;
    }

    std::vector<std::uint16_t> groups;
    groups.reserve(8);
    groups.insert(groups.end(), leftGroups.begin(), leftGroups.end());
    for (std::size_t i = 0; i < zeroCount; ++i) {
        groups.push_back(0);
    }
    groups.insert(groups.end(), rightGroups.begin(), rightGroups.end());
    groups.insert(groups.end(), trailingV4Groups.begin(), trailingV4Groups.end());

    if (groups.size() != 8U) {
        return false;
    }
    for (std::size_t i = 0; i < 8U; ++i) {
        address[i * 2U] = static_cast<std::uint8_t>((groups[i] >> 8) & 0xFFU);
        address[i * 2U + 1U] = static_cast<std::uint8_t>(groups[i] & 0xFFU);
    }
    return true;
}

bool parseIpv4Prefix(const std::string& text, Ipv4Prefix& prefix) {
    std::string addressText = text;
    std::string lengthText;
    std::uint8_t length = 32;

    const std::size_t slash = text.find('/');
    if (slash != std::string::npos) {
        addressText = text.substr(0, slash);
        lengthText = text.substr(slash + 1);
        unsigned value = 0;
        if (!parseDecimalValue(lengthText, 32U, value)) {
            return false;
        }
        length = static_cast<std::uint8_t>(value);
    }

    std::uint32_t address = 0;
    if (!parseIpv4Address(addressText, address)) {
        return false;
    }
    prefix.address = address;
    prefix.prefixLength = length;
    return true;
}

bool parseIpv6Prefix(const std::string& text, Ipv6Prefix& prefix) {
    std::string addressText = text;
    std::string lengthText;
    std::uint8_t length = 128;

    const std::size_t slash = text.find('/');
    if (slash != std::string::npos) {
        addressText = text.substr(0, slash);
        lengthText = text.substr(slash + 1);
        unsigned value = 0;
        if (!parseDecimalValue(lengthText, 128U, value)) {
            return false;
        }
        length = static_cast<std::uint8_t>(value);
    }

    std::array<std::uint8_t, 16> address{};
    if (!parseIpv6Address(addressText, address)) {
        return false;
    }
    prefix.address = address;
    prefix.prefixLength = length;
    return true;
}

bool ipv4PrefixContains(const Ipv4Prefix& prefix, std::uint32_t address) {
    if (prefix.prefixLength == 0U) {
        return true;
    }
    const std::uint32_t mask =
        static_cast<std::uint32_t>(0xFFFFFFFFU << (32 - prefix.prefixLength));
    return (address & mask) == (prefix.address & mask);
}

bool ipv6PrefixContains(const Ipv6Prefix& prefix,
                        const std::array<std::uint8_t, 16>& address) {
    const std::uint8_t fullBytes = static_cast<std::uint8_t>(prefix.prefixLength / 8U);
    const std::uint8_t remainingBits = static_cast<std::uint8_t>(prefix.prefixLength % 8U);

    for (std::uint8_t i = 0; i < fullBytes; ++i) {
        if (address[i] != prefix.address[i]) {
            return false;
        }
    }
    if (remainingBits != 0U && fullBytes < 16U) {
        const std::uint8_t mask =
            static_cast<std::uint8_t>(0xFFU << (8 - remainingBits));
        if ((address[fullBytes] & mask) != (prefix.address[fullBytes] & mask)) {
            return false;
        }
    }
    return true;
}

} // namespace mpgre
