// acpivfy/endian.hpp - little-endian, bounds-checked binary readers.
#pragma once

#include <cstddef>
#include <cstdint>

#include "report.hpp"

namespace acpivfy {

// A view over a contiguous firmware table image. Every access is checked
// against the declared image bounds; nothing ever reads past the buffer.
class ByteView {
public:
    ByteView() = default;
    ByteView(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

    const std::uint8_t* Data() const { return data_; }
    std::size_t Size() const { return size_; }
    bool Empty() const { return size_ == 0; }

    bool InBounds(std::size_t offset, std::size_t length) const {
        if (data_ == nullptr) {
            return false;
        }
        return length <= size_ && offset <= size_ - length;
    }

    std::uint8_t U8(std::size_t offset) const {
        if (!InBounds(offset, 1)) {
            return 0;
        }
        return data_[offset];
    }
    std::uint16_t U16(std::size_t offset) const {
        if (!InBounds(offset, 2)) {
            return 0;
        }
        return static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(data_[offset]) |
            (static_cast<std::uint16_t>(data_[offset + 1]) << 8));
    }
    std::uint32_t U32(std::size_t offset) const {
        if (!InBounds(offset, 4)) {
            return 0;
        }
        return static_cast<std::uint32_t>(data_[offset]) |
               (static_cast<std::uint32_t>(data_[offset + 1]) << 8) |
               (static_cast<std::uint32_t>(data_[offset + 2]) << 16) |
               (static_cast<std::uint32_t>(data_[offset + 3]) << 24);
    }
    std::uint64_t U64(std::size_t offset) const {
        if (!InBounds(offset, 8)) {
            return 0;
        }
        std::uint64_t value = 0;
        for (std::size_t index = 0; index < 8; ++index) {
            value |= static_cast<std::uint64_t>(data_[offset + index])
                     << static_cast<unsigned>(index * 8U);
        }
        return value;
    }

    bool CheckRange(std::size_t offset, std::size_t length, Report& report,
                    Code code, const char* what) const {
        if (InBounds(offset, length)) {
            return true;
        }
        report.Error(code, std::string(what) + " extends past the table image", offset);
        return false;
    }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

// Signed but never-negative offset arithmetic for length-driven parsing.
inline bool CheckedAdd(std::size_t lhs, std::size_t rhs, std::size_t& result) {
    if (rhs > static_cast<std::size_t>(-1) - lhs) {
        return false;
    }
    result = lhs + rhs;
    return true;
}

// Sum with an unsigned 32-bit length as stored in the firmware structures.
inline bool CheckedAdd32(std::uint64_t base, std::uint32_t length,
                         std::uint64_t& result) {
    const std::uint64_t addend = static_cast<std::uint64_t>(length);
    if (addend > static_cast<std::uint64_t>(-1) - base) {
        return false;
    }
    result = base + addend;
    return true;
}

}  // namespace acpivfy
