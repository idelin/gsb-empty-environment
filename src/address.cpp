#include "srv6/address.hpp"

#include <cstring>
#include <vector>

namespace srv6 {
namespace {

constexpr std::size_t kNoPos = std::string_view::npos;

bool parseHexGroup(std::string_view token, std::uint16_t& out) noexcept {
    if (token.empty() || token.size() > 4u) {
        return false;
    }
    std::uint16_t value = 0;
    for (const char c : token) {
        unsigned digit = 0;
        if (c >= '0' && c <= '9') {
            digit = static_cast<unsigned>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<unsigned>(c - 'a') + 10u;
        } else if (c >= 'A' && c <= 'F') {
            digit = static_cast<unsigned>(c - 'A') + 10u;
        } else {
            return false;
        }
        value = static_cast<std::uint16_t>((value << 4) | digit);
    }
    out = value;
    return true;
}

bool parseIpv4Groups(std::string_view token, std::uint16_t& hi, std::uint16_t& lo) noexcept {
    std::array<unsigned, 4> octets{};
    std::size_t index = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= token.size(); ++i) {
        if (i == token.size() || token[i] == '.') {
            if (index >= octets.size() || i == start) {
                return false;
            }
            unsigned value = 0;
            for (std::size_t j = start; j < i; ++j) {
                const char c = token[j];
                if (c < '0' || c > '9') {
                    return false;
                }
                value = value * 10u + static_cast<unsigned>(c - '0');
                if (value > 255u) {
                    return false;
                }
            }
            octets[index] = value;
            ++index;
            start = i + 1u;
        }
    }
    if (index != 4u) {
        return false;
    }
    hi = static_cast<std::uint16_t>((octets[0] << 8) | octets[1]);
    lo = static_cast<std::uint16_t>((octets[2] << 8) | octets[3]);
    return true;
}

bool parseSide(std::string_view part, std::vector<std::uint16_t>& out, bool allow_ipv4_tail) {
    if (part.empty()) {
        return true;
    }
    std::size_t start = 0;
    for (;;) {
        const std::size_t colon = part.find(':', start);
        const std::string_view token =
            (colon == kNoPos) ? part.substr(start) : part.substr(start, colon - start);
        if (token.empty()) {
            return false;
        }
        if (token.find('.') != kNoPos) {
            if (!allow_ipv4_tail || colon != kNoPos) {
                return false;
            }
            std::uint16_t hi = 0;
            std::uint16_t lo = 0;
            if (!parseIpv4Groups(token, hi, lo)) {
                return false;
            }
            out.push_back(hi);
            out.push_back(lo);
        } else {
            std::uint16_t group = 0;
            if (!parseHexGroup(token, group)) {
                return false;
            }
            out.push_back(group);
        }
        if (colon == kNoPos) {
            break;
        }
        start = colon + 1u;
    }
    return true;
}

void appendHexGroup(std::string& out, std::uint16_t value) {
    static const char* digits = "0123456789abcdef";
    bool started = false;
    for (int shift = 12; shift >= 0; shift -= 4) {
        const unsigned nibble =
            (static_cast<unsigned>(value) >> static_cast<unsigned>(shift)) & 0x0Fu;
        if (nibble != 0u || started || shift == 0) {
            out.push_back(digits[nibble]);
            started = true;
        }
    }
}

}  // namespace

Ipv6Address Ipv6Address::fromBytes(const std::uint8_t* p) noexcept {
    Ipv6Address address;
    std::memcpy(address.data.data(), p, address.data.size());
    return address;
}

void Ipv6Address::writeTo(std::uint8_t* p) const noexcept {
    std::memcpy(p, data.data(), data.size());
}

bool Ipv6Address::parse(std::string_view text, Ipv6Address& out) {
    if (text.empty()) {
        return false;
    }

    const std::size_t dc = text.find("::");
    if (dc != kNoPos && text.find("::", dc + 2u) != kNoPos) {
        return false;
    }

    std::vector<std::uint16_t> left;
    std::vector<std::uint16_t> right;
    std::array<std::uint16_t, 8> groups{};

    if (dc == kNoPos) {
        if (!parseSide(text, left, true) || left.size() != groups.size()) {
            return false;
        }
        for (std::size_t i = 0; i < groups.size(); ++i) {
            groups[i] = left[i];
        }
    } else {
        if (!parseSide(text.substr(0, dc), left, false) ||
            !parseSide(text.substr(dc + 2u), right, true)) {
            return false;
        }
        if (left.size() + right.size() > 7u) {
            return false;
        }
        for (std::size_t i = 0; i < left.size(); ++i) {
            groups[i] = left[i];
        }
        const std::size_t right_start = groups.size() - right.size();
        for (std::size_t i = 0; i < right.size(); ++i) {
            groups[right_start + i] = right[i];
        }
    }

    Ipv6Address result;
    for (std::size_t i = 0; i < groups.size(); ++i) {
        result.data[2u * i] = static_cast<std::uint8_t>(groups[i] >> 8);
        result.data[2u * i + 1u] = static_cast<std::uint8_t>(groups[i] & 0xFFu);
    }
    out = result;
    return true;
}

std::string Ipv6Address::toString() const {
    std::array<std::uint16_t, 8> groups{};
    for (std::size_t i = 0; i < groups.size(); ++i) {
        groups[i] = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(data[2u * i]) << 8) |
            static_cast<std::uint16_t>(data[2u * i + 1u]));
    }

    std::size_t best_start = groups.size();
    std::size_t best_len = 0;
    std::size_t i = 0;
    while (i < groups.size()) {
        if (groups[i] != 0) {
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < groups.size() && groups[j] == 0) {
            ++j;
        }
        const std::size_t len = j - i;
        if (len >= 2u && len > best_len) {
            best_start = i;
            best_len = len;
        }
        i = j;
    }

    std::string out;
    i = 0;
    while (i < groups.size()) {
        if (i == best_start) {
            out += "::";
            i += best_len;
            continue;
        }
        if (!out.empty() && out.back() != ':') {
            out.push_back(':');
        }
        appendHexGroup(out, groups[i]);
        ++i;
    }
    if (out.empty()) {
        out = "::";
    }
    return out;
}

bool Ipv6Address::isZero() const noexcept {
    for (const std::uint8_t b : data) {
        if (b != 0u) {
            return false;
        }
    }
    return true;
}

bool Ipv6Address::matchesPrefix(const Ipv6Address& prefix, unsigned prefix_len) const noexcept {
    if (prefix_len > 128u) {
        return false;
    }
    const unsigned full_bytes = prefix_len / 8u;
    for (unsigned i = 0; i < full_bytes; ++i) {
        if (data[i] != prefix.data[i]) {
            return false;
        }
    }
    const unsigned remainder = prefix_len % 8u;
    if (remainder != 0u) {
        const std::uint8_t mask = static_cast<std::uint8_t>(0xFFu << (8u - remainder));
        if ((data[full_bytes] & mask) != (prefix.data[full_bytes] & mask)) {
            return false;
        }
    }
    return true;
}

bool operator==(const Ipv6Address& a, const Ipv6Address& b) noexcept {
    return a.data == b.data;
}

bool operator!=(const Ipv6Address& a, const Ipv6Address& b) noexcept {
    return !(a == b);
}

bool operator<(const Ipv6Address& a, const Ipv6Address& b) noexcept {
    return a.data < b.data;
}

Ipv4Address Ipv4Address::fromBytes(const std::uint8_t* p) noexcept {
    Ipv4Address address;
    std::memcpy(address.data.data(), p, address.data.size());
    return address;
}

void Ipv4Address::writeTo(std::uint8_t* p) const noexcept {
    std::memcpy(p, data.data(), data.size());
}

bool Ipv4Address::parse(std::string_view text, Ipv4Address& out) {
    std::uint16_t hi = 0;
    std::uint16_t lo = 0;
    if (!parseIpv4Groups(text, hi, lo)) {
        return false;
    }
    Ipv4Address result;
    result.data[0] = static_cast<std::uint8_t>(hi >> 8);
    result.data[1] = static_cast<std::uint8_t>(hi & 0xFFu);
    result.data[2] = static_cast<std::uint8_t>(lo >> 8);
    result.data[3] = static_cast<std::uint8_t>(lo & 0xFFu);
    out = result;
    return true;
}

std::string Ipv4Address::toString() const {
    std::string out;
    for (std::size_t i = 0; i < data.size(); ++i) {
        if (i != 0u) {
            out.push_back('.');
        }
        out += std::to_string(static_cast<unsigned>(data[i]));
    }
    return out;
}

bool Ipv4Address::matchesPrefix(const Ipv4Address& prefix, unsigned prefix_len) const noexcept {
    if (prefix_len > 32u) {
        return false;
    }
    const unsigned full_bytes = prefix_len / 8u;
    for (unsigned i = 0; i < full_bytes; ++i) {
        if (data[i] != prefix.data[i]) {
            return false;
        }
    }
    const unsigned remainder = prefix_len % 8u;
    if (remainder != 0u) {
        const std::uint8_t mask = static_cast<std::uint8_t>(0xFFu << (8u - remainder));
        if ((data[full_bytes] & mask) != (prefix.data[full_bytes] & mask)) {
            return false;
        }
    }
    return true;
}

bool operator==(const Ipv4Address& a, const Ipv4Address& b) noexcept {
    return a.data == b.data;
}

bool operator!=(const Ipv4Address& a, const Ipv4Address& b) noexcept {
    return !(a == b);
}

bool operator<(const Ipv4Address& a, const Ipv4Address& b) noexcept {
    return a.data < b.data;
}

}  // namespace srv6
