#pragma once

#include "p25_security/common.hpp"

namespace p25sec {

class BitReader {
public:
    BitReader(const Byte* data, std::size_t byte_size) noexcept
        : data_(data), bit_count_(byte_size * 8U) {}

    bool read_bits(std::size_t count, std::uint64_t& value) noexcept {
        if (count == 0 || count > 64 || position_ + count > bit_count_) {
            return false;
        }
        value = 0;
        for (std::size_t index = 0; index < count; ++index) {
            const std::size_t byte_index = position_ / 8U;
            const unsigned bit_index = static_cast<unsigned>(7U - (position_ % 8U));
            const Byte bit = static_cast<Byte>((data_[byte_index] >> bit_index) & 1U);
            value = (value << 1) | bit;
            ++position_;
        }
        return true;
    }

    bool read_bytes(std::size_t count, Byte* output) noexcept {
        for (std::size_t index = 0; index < count; ++index) {
            std::uint64_t byte_value = 0;
            if (!read_bits(8, byte_value)) {
                return false;
            }
            output[index] = static_cast<Byte>(byte_value);
        }
        return true;
    }

    std::size_t position() const noexcept { return position_; }
    std::size_t total_bits() const noexcept { return bit_count_; }
    std::size_t remaining_bits() const noexcept { return bit_count_ - position_; }

private:
    const Byte* data_;
    std::size_t bit_count_;
    std::size_t position_ = 0;
};

class BitWriter {
public:
    BitWriter() = default;

    bool write_bits(std::uint64_t value, std::size_t count) {
        if (count == 0 || count > 64) {
            return false;
        }
        for (std::size_t index = count; index > 0; --index) {
            const Byte bit = static_cast<Byte>((value >> (index - 1U)) & 1U);
            const std::size_t byte_index = bit_position_ / 8U;
            if (bytes_.size() <= byte_index) {
                bytes_.push_back(0);
            }
            const unsigned bit_index = static_cast<unsigned>(7U - (bit_position_ % 8U));
            if (bit != 0) {
                bytes_[byte_index] = static_cast<Byte>(bytes_[byte_index] | (1U << bit_index));
            }
            ++bit_position_;
        }
        return true;
    }

    bool write_bytes(const Byte* data, std::size_t size) {
        for (std::size_t index = 0; index < size; ++index) {
            if (!write_bits(data[index], 8)) {
                return false;
            }
        }
        return true;
    }

    bool write_bytes(const Bytes& data) {
        return write_bytes(data.data(), data.size());
    }

    bool write_mi(const Mi& mi) {
        return write_bytes(mi.data(), mi.size());
    }

    void align_to_byte() {
        while (bit_position_ % 8U != 0) {
            if (!write_bits(0, 1)) {
                break;
            }
        }
    }

    const Bytes& bytes() const noexcept { return bytes_; }
    std::size_t bit_position() const noexcept { return bit_position_; }

private:
    Bytes bytes_;
    std::size_t bit_position_ = 0;
};

} // namespace p25sec
