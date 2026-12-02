#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace spdmv {

using Bytes = std::vector<uint8_t>;

// Non-owning byte view used by the parser so callers can pass wire buffers
// without copying.
struct ByteView {
    const uint8_t* ptr = nullptr;
    size_t len = 0;

    ByteView() = default;
    ByteView(const uint8_t* p, size_t n) : ptr(p), len(n) {}
    explicit ByteView(const Bytes& b) : ptr(b.data()), len(b.size()) {}

    const uint8_t* data() const { return ptr; }
    size_t size() const { return len; }
    bool empty() const { return len == 0; }
    uint8_t operator[](size_t i) const { return ptr[i]; }
};

// All SPDM multi-byte fields are little-endian (DSP0274 wire encoding).
uint16_t leRead16(const uint8_t* p);
uint32_t leRead24(const uint8_t* p);  // 3-byte unsigned
uint32_t leRead32(const uint8_t* p);

void leWrite16(uint8_t* p, uint16_t value);
void leWrite24(uint8_t* p, uint32_t value);
void leWrite32(uint8_t* p, uint32_t value);

uint32_t popcount32(uint32_t value);

// True iff exactly one bit is set (rejects zero selection and multi-bit masks).
bool exactlyOneBit(uint32_t mask);

// Constant-time byte comparison for MAC / digest checks.
bool constantTimeEqual(const uint8_t* a, const uint8_t* b, size_t len);

std::string toHex(const uint8_t* p, size_t len);
std::string toHex(const Bytes& bytes);

// Append helpers used by the message builders.
void appendByte(Bytes& out, uint8_t value);
void appendBytes(Bytes& out, const uint8_t* p, size_t len);
void appendBytes(Bytes& out, const Bytes& bytes);
void appendLe16(Bytes& out, uint16_t value);
void appendLe24(Bytes& out, uint32_t value);
void appendLe32(Bytes& out, uint32_t value);

Bytes concatBytes(const Bytes& a, const Bytes& b);
Bytes concatBytes(const Bytes& a, const uint8_t* b, size_t bLength);

}  // namespace spdmv
