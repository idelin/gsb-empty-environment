#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace rfid::wire {

class BitWriter {
public:
    void writeBits(std::uint64_t value, std::size_t bitCount) {
        if (bitCount == 0 || bitCount > 64) {
            return;
        }
        ensureCapacity((bitPosition_ + bitCount + 7U) / 8U);
        for (std::size_t index = bitCount; index > 0; --index) {
            const std::size_t bitIndex = index - 1;
            const std::uint8_t bit = static_cast<std::uint8_t>(
                (value >> bitIndex) & 0x01U);
            const std::size_t byteIndex = bitPosition_ / 8U;
            const std::uint8_t bitInByte = static_cast<std::uint8_t>(
                7U - (bitPosition_ % 8U));
            data_[byteIndex] |= static_cast<std::uint8_t>(bit << bitInByte);
            ++bitPosition_;
        }
    }

    void writeByte(std::uint8_t value) {
        writeBits(value, 8);
    }

    void writeBytes(const std::uint8_t* bytes, std::size_t length) {
        for (std::size_t index = 0; index < length; ++index) {
            writeByte(bytes[index]);
        }
    }

    template <std::size_t N>
    void writeBytes(const std::array<std::uint8_t, N>& bytes) {
        writeBytes(bytes.data(), N);
    }

    // Pads the remainder of the current byte with zero bits.
    void alignToByte() {
        while ((bitPosition_ % 8U) != 0) {
            writeBits(0, 1);
        }
    }

    std::vector<std::uint8_t> take() {
        alignToByte();
        std::vector<std::uint8_t> result;
        result.swap(data_);
        bitPosition_ = 0;
        return result;
    }

    std::size_t bitPosition() const { return bitPosition_; }
    std::size_t byteSize() const { return (bitPosition_ + 7U) / 8U; }

private:
    void ensureCapacity(std::size_t requiredBytes) {
        if (data_.size() < requiredBytes) {
            data_.resize(requiredBytes, 0);
        }
    }

    std::vector<std::uint8_t> data_;
    std::size_t bitPosition_ = 0;
};

class BitReader {
public:
    BitReader(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    explicit BitReader(const std::vector<std::uint8_t>& data)
        : data_(data.data()), size_(data.size()) {}

    bool readBits(std::size_t bitCount, std::uint64_t& value) {
        if (bitCount == 0 || bitCount > 64 ||
            bitPosition_ + bitCount > size_ * 8U) {
            return false;
        }
        value = 0;
        for (std::size_t index = 0; index < bitCount; ++index) {
            const std::size_t byteIndex = bitPosition_ / 8U;
            const std::uint8_t bitInByte = static_cast<std::uint8_t>(
                7U - (bitPosition_ % 8U));
            const std::uint8_t bit =
                static_cast<std::uint8_t>((data_[byteIndex] >> bitInByte) & 0x01U);
            value = (value << 1) | bit;
            ++bitPosition_;
        }
        return true;
    }

    bool readByte(std::uint8_t& value) {
        std::uint64_t temporary = 0;
        if (!readBits(8, temporary)) {
            return false;
        }
        value = static_cast<std::uint8_t>(temporary);
        return true;
    }

    bool readBytes(std::uint8_t* output, std::size_t length) {
        if (bitPosition_ % 8U != 0 || bitPosition_ + length * 8U > size_ * 8U) {
            return false;
        }
        std::memcpy(output, data_ + bitPosition_ / 8U, length);
        bitPosition_ += length * 8U;
        return true;
    }

    template <std::size_t N>
    bool readBytes(std::array<std::uint8_t, N>& output) {
        return readBytes(output.data(), N);
    }

    void alignToByte() {
        if (bitPosition_ % 8U != 0) {
            bitPosition_ = (bitPosition_ + 7U) & ~static_cast<std::size_t>(7U);
        }
    }

    std::size_t bitPosition() const { return bitPosition_; }
    std::size_t remainingBits() const {
        return size_ * 8U - bitPosition_;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t bitPosition_ = 0;
};

}  // namespace rfid::wire
