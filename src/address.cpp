#include "eigrpsec/address.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

namespace eigrpsec {

namespace {

bool parseIpv4(const std::string& text, std::array<uint8_t, 16>& out) {
    unsigned parts[4] = {0, 0, 0, 0};
    int consumed = 0;
    const int matched = std::sscanf(text.c_str(), "%u.%u.%u.%u%n",
                                   &parts[0], &parts[1], &parts[2], &parts[3], &consumed);
    if (matched != 4 || consumed != static_cast<int>(text.size())) {
        return false;
    }
    for (int index = 0; index < 4; ++index) {
        if (parts[index] > 255) {
            return false;
        }
        out[index] = static_cast<uint8_t>(parts[index]);
    }
    return true;
}

int hexDigit(char character) {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}

// Parses a subset of IPv6 textual notation (hex groups, "::" compression and
// an optional trailing dotted-quad IPv4 tail).
bool parseIpv6(const std::string& text, std::array<uint8_t, 16>& out) {
    std::string core = text;
    std::array<uint8_t, 16> tail{};

    const std::size_t colonColon = core.find("::");
    if (colonColon != std::string::npos && core.find("::", colonColon + 2) != std::string::npos) {
        return false;
    }

    const std::size_t lastColon = core.rfind(':');
    if (lastColon != std::string::npos && core.find('.', lastColon) != std::string::npos) {
        const std::string ipv4Tail = core.substr(lastColon + 1);
        std::array<uint8_t, 16> v4{};
        if (!parseIpv4(ipv4Tail, v4)) {
            return false;
        }
        tail[0] = v4[0];
        tail[1] = v4[1];
        tail[2] = v4[2];
        tail[3] = v4[3];
        core.resize(lastColon + 1);
    }

    std::array<uint16_t, 8> groups{};
    int groupCount = 0;
    std::size_t index = 0;

    auto parseGroup = [&](const std::string& group) -> bool {
        if (group.empty() || group.size() > 4) return false;
        uint16_t value = 0;
        for (char character : group) {
            const int digit = hexDigit(character);
            if (digit < 0) return false;
            value = static_cast<uint16_t>((value << 4) | digit);
        }
        if (groupCount >= 8) return false;
        groups[groupCount++] = value;
        return true;
    };

    if (colonColon != std::string::npos) {
        const std::string before = core.substr(0, colonColon);
        const std::string after = core.substr(colonColon + 2);

        std::vector<uint16_t> left;
        std::size_t start = 0;
        while (start < before.size()) {
            const std::size_t separator = before.find(':', start);
            const std::string group = before.substr(
                start, separator == std::string::npos ? std::string::npos : separator - start);
            if (!parseGroup(group)) return false;
            left.push_back(groups[groupCount - 1]);
            if (separator == std::string::npos) break;
            start = separator + 1;
        }

        std::vector<uint16_t> right;
        start = 0;
        while (start < after.size()) {
            const std::size_t separator = after.find(':', start);
            const std::string group = after.substr(
                start, separator == std::string::npos ? std::string::npos : separator - start);
            if (!parseGroup(group)) return false;
            right.push_back(groups[groupCount - 1]);
            if (separator == std::string::npos) break;
            start = separator + 1;
        }

        const int missing = 8 - static_cast<int>(left.size()) - static_cast<int>(right.size());
        if (missing < 0) return false;

        groupCount = 0;
        for (uint16_t value : left) groups[groupCount++] = value;
        for (int fill = 0; fill < missing; ++fill) groups[groupCount++] = 0;
        for (uint16_t value : right) groups[groupCount++] = value;
    } else {
        while (index < core.size()) {
            const std::size_t separator = core.find(':', index);
            const std::string group = core.substr(
                index, separator == std::string::npos ? std::string::npos : separator - index);
            if (!parseGroup(group)) return false;
            if (separator == std::string::npos) break;
            index = separator + 1;
        }
    }

    if (groupCount != 8) {
        return false;
    }

    for (int group = 0; group < 8; ++group) {
        out[group * 2] = static_cast<uint8_t>(groups[group] >> 8);
        out[group * 2 + 1] = static_cast<uint8_t>(groups[group] & 0xff);
    }

    if (!tail[0] && !tail[1] && !tail[2] && !tail[3]) {
        return true;
    }
    // A trailing IPv4 tail occupies the final 32 bits of the address.
    out[12] = tail[0];
    out[13] = tail[1];
    out[14] = tail[2];
    out[15] = tail[3];
    return true;
}

} // namespace

IpAddress IpAddress::ipv4(const std::array<uint8_t, 4>& bytes) {
    IpAddress address;
    address.family_ = AddressFamily::IPv4;
    address.octets_.fill(0);
    std::memcpy(address.octets_.data(), bytes.data(), 4);
    return address;
}

IpAddress IpAddress::ipv4(uint32_t addressInNetworkOrder) {
    std::array<uint8_t, 4> bytes{
        static_cast<uint8_t>(addressInNetworkOrder >> 24),
        static_cast<uint8_t>(addressInNetworkOrder >> 16),
        static_cast<uint8_t>(addressInNetworkOrder >> 8),
        static_cast<uint8_t>(addressInNetworkOrder)};
    return ipv4(bytes);
}

IpAddress IpAddress::ipv6(const std::array<uint8_t, 16>& bytes) {
    IpAddress address;
    address.family_ = AddressFamily::IPv6;
    address.octets_ = bytes;
    return address;
}

std::optional<IpAddress> IpAddress::parse(const std::string& text) {
    std::array<uint8_t, 16> bytes{};
    if (text.find(':') == std::string::npos) {
        if (parseIpv4(text, bytes)) {
            return ipv4(std::array<uint8_t, 4>{bytes[0], bytes[1], bytes[2], bytes[3]});
        }
        return std::nullopt;
    }
    if (parseIpv6(text, bytes)) {
        return ipv6(bytes);
    }
    return std::nullopt;
}

std::string IpAddress::toString() const {
    char buffer[64];
    if (family_ == AddressFamily::IPv4) {
        std::snprintf(buffer, sizeof(buffer), "%u.%u.%u.%u",
                      octets_[0], octets_[1], octets_[2], octets_[3]);
        return buffer;
    }

    uint16_t groups[8];
    for (int index = 0; index < 8; ++index) {
        groups[index] = static_cast<uint16_t>((octets_[index * 2] << 8) | octets_[index * 2 + 1]);
    }

    int bestStart = -1;
    int bestLength = 0;
    int currentStart = -1;
    int currentLength = 0;
    for (int index = 0; index < 8; ++index) {
        if (groups[index] == 0) {
            if (currentStart < 0) currentStart = index;
            ++currentLength;
            if (currentLength > bestLength) {
                bestStart = currentStart;
                bestLength = currentLength;
            }
        } else {
            currentStart = -1;
            currentLength = 0;
        }
    }
    if (bestLength < 2) {
        bestStart = -1;
        bestLength = 0;
    }

    std::string result;
    for (int index = 0; index < 8; ++index) {
        if (bestLength > 0 && index == bestStart) {
            result += "::";
            index += bestLength - 1;
            continue;
        }
        if (!result.empty() && result.back() != ':') {
            result.push_back(':');
        }
        char groupBuffer[8];
        std::snprintf(groupBuffer, sizeof(groupBuffer), "%x", groups[index]);
        result += groupBuffer;
    }
    return result;
}

bool IpAddress::operator==(const IpAddress& other) const {
    if (family_ != other.family_) return false;
    const std::size_t length = size();
    return std::memcmp(octets_.data(), other.octets_.data(), length) == 0;
}

bool IpAddress::operator<(const IpAddress& other) const {
    if (family_ != other.family_) {
        return family_ < other.family_;
    }
    return std::memcmp(octets_.data(), other.octets_.data(), 16) < 0;
}

} // namespace eigrpsec
