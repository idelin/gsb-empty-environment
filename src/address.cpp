#include "shim6/address.hpp"

#include <array>
#include <cctype>
#include <cstdio>
#include <sstream>

namespace shim6 {

Ipv6Address Ipv6Address::fromWords(std::uint16_t w0, std::uint16_t w1,
                                   std::uint16_t w2, std::uint16_t w3,
                                   std::uint16_t w4, std::uint16_t w5,
                                   std::uint16_t w6, std::uint16_t w7) {
    Ipv6Address address;
    const std::uint16_t words[8] = {w0, w1, w2, w3, w4, w5, w6, w7};
    for (std::size_t i = 0; i < 8; ++i) {
        address.bytes[i * 2] = static_cast<std::uint8_t>((words[i] >> 8) & 0xffU);
        address.bytes[i * 2 + 1] = static_cast<std::uint8_t>(words[i] & 0xffU);
    }
    return address;
}

namespace {

int hexValue(char character) {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}

bool parseHexGroup(std::string_view group, std::uint16_t& value) {
    if (group.empty() || group.size() > 4) return false;
    unsigned int parsed = 0;
    for (char character : group) {
        int digit = hexValue(character);
        if (digit < 0) return false;
        parsed = parsed * 16U + static_cast<unsigned>(digit);
    }
    value = static_cast<std::uint16_t>(parsed);
    return true;
}

bool parseIpv4Suffix(std::string_view text, std::array<std::uint16_t, 2>& words) {
    std::array<std::uint32_t, 4> octets{};
    std::size_t index = 0;
    for (std::size_t part = 0; part < 4; ++part) {
        std::uint32_t value = 0;
        int digits = 0;
        while (index < text.size() && text[index] != '.') {
            if (text[index] < '0' || text[index] > '9' || digits >= 3) return false;
            value = value * 10U + static_cast<std::uint32_t>(text[index] - '0');
            ++digits;
            ++index;
        }
        if (digits == 0 || value > 255) return false;
        octets[part] = value;
        if (part < 3) {
            if (index >= text.size() || text[index] != '.') return false;
            ++index;
        }
    }
    if (index != text.size()) return false;
    words[0] = static_cast<std::uint16_t>((octets[0] << 8) | octets[1]);
    words[1] = static_cast<std::uint16_t>((octets[2] << 8) | octets[3]);
    return true;
}

std::vector<std::uint16_t> splitGroups(std::string_view text, bool& ok) {
    std::vector<std::uint16_t> groups;
    ok = true;
    if (text.empty()) {
        return groups;
    }
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t colon = text.find(':', start);
        std::string_view group = text.substr(start, colon == std::string_view::npos
                                                          ? std::string_view::npos
                                                          : colon - start);
        if (!group.empty() && group.find('.') != std::string_view::npos) {
            std::array<std::uint16_t, 2> ipv4{};
            if (!parseIpv4Suffix(group, ipv4)) {
                ok = false;
                return {};
            }
            groups.push_back(ipv4[0]);
            groups.push_back(ipv4[1]);
        } else {
            std::uint16_t value = 0;
            if (!parseHexGroup(group, value)) {
                ok = false;
                return {};
            }
            groups.push_back(value);
        }
        if (colon == std::string_view::npos) break;
        start = colon + 1;
    }
    return groups;
}

} // namespace

std::optional<Ipv6Address> Ipv6Address::parse(std::string_view text) {
    std::size_t zone = text.find('%');
    if (zone != std::string_view::npos) {
        text = text.substr(0, zone);
    }
    if (text.empty()) return std::nullopt;

    std::string text_owned{text};
    std::size_t double_colon = text_owned.find("::");
    if (double_colon != std::string::npos) {
        if (text_owned.find("::", double_colon + 2) != std::string::npos) {
            return std::nullopt;
        }
        std::string_view left_view{text_owned.data(), double_colon};
        std::string_view right_view{text_owned.data() + double_colon + 2,
                                    text_owned.size() - double_colon - 2};
        bool left_ok = false;
        bool right_ok = false;
        std::vector<std::uint16_t> left = splitGroups(left_view, left_ok);
        std::vector<std::uint16_t> right = splitGroups(right_view, right_ok);
        if (!left_ok || !right_ok) return std::nullopt;
        if (left.size() + right.size() > 8) return std::nullopt;
        std::array<std::uint16_t, 8> words{};
        std::size_t position = 0;
        for (std::uint16_t word : left) words[position++] = word;
        std::size_t fill = 8 - left.size() - right.size();
        position += fill;
        for (std::uint16_t word : right) words[position++] = word;
        if (position != 8) return std::nullopt;
        return fromWords(words[0], words[1], words[2], words[3], words[4], words[5],
                         words[6], words[7]);
    }

    bool ok = false;
    std::vector<std::uint16_t> groups = splitGroups(text, ok);
    if (!ok || groups.size() != 8) return std::nullopt;
    return fromWords(groups[0], groups[1], groups[2], groups[3], groups[4],
                     groups[5], groups[6], groups[7]);
}

std::string Ipv6Address::toString() const {
    std::array<std::uint16_t, 8> words{};
    for (std::size_t i = 0; i < 8; ++i) {
        words[i] = static_cast<std::uint16_t>((bytes[i * 2] << 8) | bytes[i * 2 + 1]);
    }

    std::size_t best_start = 0;
    std::size_t best_length = 0;
    std::size_t current_start = 0;
    std::size_t current_length = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        if (words[i] == 0) {
            if (current_length == 0) current_start = i;
            ++current_length;
            if (current_length > best_length) {
                best_length = current_length;
                best_start = current_start;
            }
        } else {
            current_length = 0;
        }
    }

    std::ostringstream stream;
    if (best_length >= 2) {
        for (std::size_t i = 0; i < best_start; ++i) {
            if (i != 0) stream << ':';
            stream << std::hex << static_cast<unsigned>(words[i]);
        }
        stream << "::";
        for (std::size_t i = best_start + best_length; i < 8; ++i) {
            if (i != best_start + best_length) stream << ':';
            stream << std::hex << static_cast<unsigned>(words[i]);
        }
    } else {
        for (std::size_t i = 0; i < 8; ++i) {
            if (i != 0) stream << ':';
            stream << std::hex << static_cast<unsigned>(words[i]);
        }
    }
    return stream.str();
}

bool Ipv6Address::isUnspecified() const {
    for (std::uint8_t value : bytes) {
        if (value != 0) return false;
    }
    return true;
}

bool Ipv6Address::isLoopback() const {
    return bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 0 && bytes[3] == 0 &&
           bytes[4] == 0 && bytes[5] == 0 && bytes[6] == 0 && bytes[7] == 0 &&
           bytes[8] == 0 && bytes[9] == 0 && bytes[10] == 0 && bytes[11] == 0 &&
           bytes[12] == 0 && bytes[13] == 0 && bytes[14] == 0 && bytes[15] == 1;
}

} // namespace shim6
