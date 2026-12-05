#pragma once

#include <cstddef>
#include <cstdint>

#include "crc32.hpp"

namespace szguard::detail {

// Bounded, non-owning cursor over a byte span.  All reads are checked;
// baseOffset is the absolute archive offset of ptr[0] for diagnostics.
struct Reader {
    const uint8_t* ptr = nullptr;
    std::size_t len = 0;
    std::size_t pos = 0;
    uint64_t baseOffset = 0;

    Reader() = default;
    Reader(const uint8_t* p, std::size_t n, uint64_t base)
        : ptr(p), len(n), baseOffset(base) {}

    std::size_t remaining() const { return len - pos; }
    bool exhausted() const { return pos >= len; }
    uint64_t currentFileOffset() const { return baseOffset + pos; }

    bool readByte(uint8_t& value) {
        if (pos >= len) return false;
        value = ptr[pos++];
        return true;
    }

    bool readLe32(uint32_t& value) {
        if (len - pos < 4) return false;
        value = loadLe32(ptr + pos);
        pos += 4;
        return true;
    }

    bool readLe64(uint64_t& value) {
        if (len - pos < 8) return false;
        value = loadLe64(ptr + pos);
        pos += 8;
        return true;
    }

    // Return a pointer into the span for n bytes and advance.
    bool take(std::size_t n, const uint8_t*& out) {
        if (n > len - pos) return false;
        out = ptr + pos;
        pos += n;
        return true;
    }

    bool skip(std::size_t n) {
        if (n > len - pos) return false;
        pos += n;
        return true;
    }
};

}  // namespace szguard::detail
