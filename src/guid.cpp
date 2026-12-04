#include "vhdx_audit/guid.hpp"

#include <cstdio>

namespace vhdx_audit {

namespace {

int hexValue(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

}  // namespace

bool Guid::isZero() const noexcept {
    for (std::uint8_t b : bytes) {
        if (b != 0) return false;
    }
    return true;
}

bool Guid::operator==(const Guid& other) const noexcept {
    return bytes == other.bytes;
}

bool Guid::operator!=(const Guid& other) const noexcept {
    return !(*this == other);
}

bool Guid::parseStrict(std::string_view canonical, Guid& out) {
    if (canonical.size() != 36) return false;
    if (canonical[8] != '-' || canonical[13] != '-' || canonical[18] != '-' ||
        canonical[23] != '-') {
        return false;
    }

    // Remove the four hyphens and lay the 32 hex digits out in canonical
    // display order as 16 big-endian-ish display bytes.
    char hexDigits[32];
    std::size_t digitIndex = 0;
    for (char c : canonical) {
        if (c == '-') continue;
        if (hexValue(c) < 0) return false;
        hexDigits[digitIndex++] = c;
    }
    if (digitIndex != 32) return false;
    std::array<std::uint8_t, 16> display{};
    for (std::size_t byte = 0; byte < 16; ++byte) {
        const int high = hexValue(hexDigits[byte * 2]);
        const int low = hexValue(hexDigits[byte * 2 + 1]);
        display[byte] = static_cast<std::uint8_t>((high << 4) | low);
    }

    // Windows binary GUID layout: Data1/Data2/Data3 are little-endian on disk;
    // Data4 is stored as the raw bytes in canonical order.
    Guid result;
    result.bytes[0] = display[3];
    result.bytes[1] = display[2];
    result.bytes[2] = display[1];
    result.bytes[3] = display[0];
    result.bytes[4] = display[5];
    result.bytes[5] = display[4];
    result.bytes[6] = display[7];
    result.bytes[7] = display[6];
    for (std::size_t i = 0; i < 8; ++i) {
        result.bytes[8 + i] = display[8 + i];
    }
    out = result;
    return true;
}

Guid Guid::parse(std::string_view canonical) {
    Guid result;
    parseStrict(canonical, result);
    return result;
}

std::string Guid::toString() const {
    const std::uint32_t d1 = static_cast<std::uint32_t>(bytes[0]) |
                             (static_cast<std::uint32_t>(bytes[1]) << 8) |
                             (static_cast<std::uint32_t>(bytes[2]) << 16) |
                             (static_cast<std::uint32_t>(bytes[3]) << 24);
    const std::uint16_t d2 = static_cast<std::uint16_t>(bytes[4]) |
                             static_cast<std::uint16_t>(bytes[5] << 8);
    const std::uint16_t d3 = static_cast<std::uint16_t>(bytes[6]) |
                             static_cast<std::uint16_t>(bytes[7] << 8);

    char buffer[40];
    std::snprintf(buffer, sizeof(buffer),
                  "%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X",
                  d1, d2, d3,
                  bytes[8], bytes[9], bytes[10], bytes[11],
                  bytes[12], bytes[13], bytes[14], bytes[15]);
    return std::string(buffer);
}

}  // namespace vhdx_audit
