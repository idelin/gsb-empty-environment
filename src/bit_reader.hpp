#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace bufr::detail {

class BitReader {
public:
    BitReader(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    bool ok() const noexcept { return !failed_; }
    bool failed() const noexcept { return failed_; }

    std::uint64_t bit_position() const noexcept { return bit_position_; }

    std::uint64_t remaining_bits() const noexcept {
        return static_cast<std::uint64_t>(size_) * 8ULL - bit_position_;
    }

    bool read_bits(unsigned count, std::uint64_t& value) {
        value = 0;
        if (failed_) return false;
        if (count == 0) return true;
        if (count > 64) {
            failed_ = true;
            return false;
        }

        if ((bit_position_ & 7ULL) == 0 && (count % 8U) == 0) {
            const unsigned byte_count = count / 8U;
            if ((bit_position_ >> 3) + byte_count > size_) {
                failed_ = true;
                return false;
            }
            const std::size_t byte_position = static_cast<std::size_t>(bit_position_ >> 3);
            if (byte_count == 8) {
                std::uint64_t packed = 0;
                std::memcpy(&packed, data_ + byte_position, 8);
                value = __builtin_bswap64(packed);
            } else {
                std::uint64_t aligned_value = 0;
                for (unsigned index = 0; index < byte_count; ++index) {
                    aligned_value = (aligned_value << 8) | data_[byte_position + index];
                }
                value = aligned_value;
            }
            bit_position_ += count;
            return true;
        }

        std::uint64_t result = 0;
        unsigned consumed = 0;
        while (consumed < count) {
            const std::uint64_t bit_index = bit_position_ + consumed;
            const std::size_t byte_index = static_cast<std::size_t>(bit_index >> 3);
            const unsigned bit_in_byte = static_cast<unsigned>(bit_index & 7ULL);
            const unsigned available = 8U - bit_in_byte;
            const unsigned take = std::min(count - consumed, available);
            if (byte_index >= size_) {
                failed_ = true;
                return false;
            }
            const unsigned shift = available - take;
            const std::uint64_t chunk =
                static_cast<std::uint64_t>(data_[byte_index] >> shift) &
                ((std::uint64_t(1) << take) - 1);
            result = (result << take) | chunk;
            consumed += take;
        }
        value = result;
        bit_position_ += count;
        return true;
    }

    bool read_bit(bool& value) {
        std::uint64_t bit = 0;
        if (!read_bits(1, bit)) return false;
        value = bit != 0;
        return true;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::uint64_t bit_position_ = 0;
    bool failed_ = false;
};

} // namespace bufr::detail
