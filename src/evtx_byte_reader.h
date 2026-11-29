#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "evtx/evtx.h"

namespace evtx {

class ByteReader {
public:
    ByteReader(const std::uint8_t* base, std::size_t size) noexcept
        : base_(base), size_(size), pos_(0) {}

    std::size_t position() const noexcept { return pos_; }
    std::size_t remaining() const noexcept { return size_ - pos_; }
    bool eof() const noexcept { return pos_ >= size_; }

    bool skip(std::size_t count) noexcept {
        if (count > size_ - pos_) {
            return false;
        }
        pos_ += count;
        return true;
    }

    bool readU8(std::uint8_t& out) noexcept {
        if (pos_ >= size_) {
            return false;
        }
        out = base_[pos_];
        ++pos_;
        return true;
    }

    bool readU16(std::uint16_t& out) noexcept {
        if (static_cast<std::size_t>(2) > size_ - pos_) {
            return false;
        }
        out = static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(base_[pos_]) |
            (static_cast<std::uint16_t>(base_[pos_ + 1]) << 8));
        pos_ += 2;
        return true;
    }

    bool readU32(std::uint32_t& out) noexcept {
        if (static_cast<std::size_t>(4) > size_ - pos_) {
            return false;
        }
        out = static_cast<std::uint32_t>(base_[pos_]) |
              (static_cast<std::uint32_t>(base_[pos_ + 1]) << 8) |
              (static_cast<std::uint32_t>(base_[pos_ + 2]) << 16) |
              (static_cast<std::uint32_t>(base_[pos_ + 3]) << 24);
        pos_ += 4;
        return true;
    }

    bool readU64(std::uint64_t& out) noexcept {
        if (static_cast<std::size_t>(8) > size_ - pos_) {
            return false;
        }
        std::uint64_t value = 0;
        for (std::size_t index = 0; index < 8; ++index) {
            value |= static_cast<std::uint64_t>(base_[pos_ + index])
                     << static_cast<unsigned>(index * 8);
        }
        pos_ += 8;
        out = value;
        return true;
    }

    bool peekU8(std::uint8_t& out) const noexcept {
        if (pos_ >= size_) {
            return false;
        }
        out = base_[pos_];
        return true;
    }

private:
    const std::uint8_t* base_;
    std::size_t size_;
    std::size_t pos_;
};

inline std::uint32_t loadU32Le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

inline std::uint64_t loadU64Le(const std::uint8_t* p) noexcept {
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < 8; ++index) {
        value |= static_cast<std::uint64_t>(p[index])
                 << static_cast<unsigned>(index * 8);
    }
    return value;
}

}  // namespace evtx
