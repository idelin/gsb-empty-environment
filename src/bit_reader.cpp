#include "bit_reader.hpp"

#include <limits>

namespace hevc_guard::detail {

BitReader::BitReader(const std::uint8_t* data, std::size_t size) noexcept
    : data_(data), size_(size) {}

bool BitReader::readBit(std::uint8_t& bit) {
    if (bitPos_ >= size_ * 8) {
        return false;
    }
    const std::size_t byteIndex = bitPos_ >> 3;
    const unsigned bitInByte = static_cast<unsigned>(7u - (bitPos_ & 7u));
    bit = static_cast<std::uint8_t>((data_[byteIndex] >> bitInByte) & 0x1u);
    ++bitPos_;
    return true;
}

bool BitReader::readBits(unsigned n, std::uint64_t& value) {
    if (n == 0 || n > 64) {
        return false;
    }
    if (bitPos_ + n > size_ * 8) {
        return false;
    }
    value = 0;
    for (unsigned i = 0; i < n; ++i) {
        std::uint8_t bit = 0;
        if (!readBit(bit)) {
            return false;
        }
        value = (value << 1) | static_cast<std::uint64_t>(bit);
    }
    return true;
}

bool BitReader::skipBits(std::size_t n) {
    if (bitPos_ + n > size_ * 8) {
        return false;
    }
    bitPos_ += n;
    return true;
}

UeStatus BitReader::readUe(std::uint32_t& value) {
    // Count the leading zero bits preceding the first 1. The spec encodes
    // codeNum = 2^zeros - 1 + suffix. Anything above 31 leading zeros would
    // make a naive 32-bit `1 << zeros` shift undefined / overflow; flag it.
    std::uint32_t zeros = 0;
    std::uint8_t bit = 0;
    for (;;) {
        if (!readBit(bit)) {
            return UeStatus::EndOfStream;
        }
        if (bit == 1) {
            break;
        }
        ++zeros;
        if (zeros > 31) {
            return UeStatus::ExpGolombOverflow;
        }
    }

    std::uint64_t suffix = 0;
    for (std::uint32_t i = 0; i < zeros; ++i) {
        if (!readBit(bit)) {
            return UeStatus::EndOfStream;
        }
        suffix = (suffix << 1) | static_cast<std::uint64_t>(bit);
    }

    const std::uint64_t codeNum =
        (std::uint64_t{1} << zeros) - 1 + suffix;
    if (codeNum > std::numeric_limits<std::uint32_t>::max()) {
        return UeStatus::ExpGolombOverflow;
    }
    value = static_cast<std::uint32_t>(codeNum);
    return UeStatus::Ok;
}

UeStatus BitReader::readSe(std::int32_t& value) {
    std::uint32_t codeNum = 0;
    const UeStatus status = readUe(codeNum);
    if (status != UeStatus::Ok) {
        return status;
    }
    // se(v) mapping: 0 -> 0, 1 -> +1, 2 -> -1, 3 -> +2, ...
    if (codeNum == 0) {
        value = 0;
    } else if ((codeNum & 1u) != 0) {
        value = static_cast<std::int32_t>((static_cast<std::uint64_t>(codeNum) + 1) / 2);
    } else {
        value = -static_cast<std::int32_t>(codeNum / 2);
    }
    return UeStatus::Ok;
}

}  // namespace hevc_guard::detail
