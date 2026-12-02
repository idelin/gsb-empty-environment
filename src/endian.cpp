#include "spdmv/endian.hpp"

#include <cstring>

namespace spdmv {

uint16_t leRead16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t leRead24(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16);
}

uint32_t leRead32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

void leWrite16(uint8_t* p, uint16_t value) {
    p[0] = static_cast<uint8_t>(value & 0xFFu);
    p[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
}

void leWrite24(uint8_t* p, uint32_t value) {
    p[0] = static_cast<uint8_t>(value & 0xFFu);
    p[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
}

void leWrite32(uint8_t* p, uint32_t value) {
    p[0] = static_cast<uint8_t>(value & 0xFFu);
    p[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
}

uint32_t popcount32(uint32_t value) {
    uint32_t count = 0;
    while (value != 0) {
        value &= value - 1;
        ++count;
    }
    return count;
}

bool exactlyOneBit(uint32_t mask) {
    return mask != 0 && (mask & (mask - 1)) == 0;
}

bool constantTimeEqual(const uint8_t* a, const uint8_t* b, size_t len) {
    uint8_t diff = 0;
    for (size_t i = 0; i < len; ++i) {
        diff = static_cast<uint8_t>(diff | (a[i] ^ b[i]));
    }
    return diff == 0;
}

std::string toHex(const uint8_t* p, size_t len) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.resize(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out[i * 2] = digits[(p[i] >> 4) & 0x0F];
        out[i * 2 + 1] = digits[p[i] & 0x0F];
    }
    return out;
}

std::string toHex(const Bytes& bytes) {
    return toHex(bytes.data(), bytes.size());
}

void appendByte(Bytes& out, uint8_t value) {
    out.push_back(value);
}

void appendBytes(Bytes& out, const uint8_t* p, size_t len) {
    if (len == 0) {
        return;
    }
    out.insert(out.end(), p, p + len);
}

void appendBytes(Bytes& out, const Bytes& bytes) {
    appendBytes(out, bytes.data(), bytes.size());
}

void appendLe16(Bytes& out, uint16_t value) {
    uint8_t tmp[2];
    leWrite16(tmp, value);
    appendBytes(out, tmp, sizeof(tmp));
}

void appendLe24(Bytes& out, uint32_t value) {
    uint8_t tmp[3];
    leWrite24(tmp, value);
    appendBytes(out, tmp, sizeof(tmp));
}

void appendLe32(Bytes& out, uint32_t value) {
    uint8_t tmp[4];
    leWrite32(tmp, value);
    appendBytes(out, tmp, sizeof(tmp));
}

Bytes concatBytes(const Bytes& a, const Bytes& b) {
    Bytes result;
    result.reserve(a.size() + b.size());
    appendBytes(result, a);
    appendBytes(result, b);
    return result;
}

Bytes concatBytes(const Bytes& a, const uint8_t* b, size_t bLength) {
    Bytes result;
    result.reserve(a.size() + bLength);
    appendBytes(result, a);
    appendBytes(result, b, bLength);
    return result;
}

}  // namespace spdmv
