#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace hdcp23 {

using ByteVector = std::vector<std::uint8_t>;

class ProtocolError : public std::runtime_error {
public:
    explicit ProtocolError(const std::string& message) : std::runtime_error(message) {}
};

inline std::uint16_t load_be_u16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) |
                                      static_cast<std::uint16_t>(p[1]));
}

inline std::uint32_t load_be_u32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline std::uint64_t load_be_u64(const std::uint8_t* p) {
    return (static_cast<std::uint64_t>(p[0]) << 56) |
           (static_cast<std::uint64_t>(p[1]) << 48) |
           (static_cast<std::uint64_t>(p[2]) << 40) |
           (static_cast<std::uint64_t>(p[3]) << 32) |
           (static_cast<std::uint64_t>(p[4]) << 24) |
           (static_cast<std::uint64_t>(p[5]) << 16) |
           (static_cast<std::uint64_t>(p[6]) << 8) |
           static_cast<std::uint64_t>(p[7]);
}

inline void store_be_u16(std::uint8_t* p, std::uint16_t value) {
    p[0] = static_cast<std::uint8_t>(value >> 8);
    p[1] = static_cast<std::uint8_t>(value);
}

inline void store_be_u32(std::uint8_t* p, std::uint32_t value) {
    p[0] = static_cast<std::uint8_t>(value >> 24);
    p[1] = static_cast<std::uint8_t>(value >> 16);
    p[2] = static_cast<std::uint8_t>(value >> 8);
    p[3] = static_cast<std::uint8_t>(value);
}

inline void store_be_u64(std::uint8_t* p, std::uint64_t value) {
    for (std::size_t i = 0; i < 8; ++i) {
        p[i] = static_cast<std::uint8_t>((value >> (56 - 8 * i)) & 0xffU);
    }
}

class ByteReader {
public:
    ByteReader(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}
    explicit ByteReader(const ByteVector& bytes) : data_(bytes.data()), size_(bytes.size()) {}

    bool has(std::size_t count) const { return pos_ + count <= size_; }
    std::size_t remaining() const { return size_ - pos_; }
    std::size_t offset() const { return pos_; }
    bool eof() const { return pos_ == size_; }

    std::uint8_t read_u8() {
        require(1);
        return data_[pos_++];
    }

    std::uint16_t read_u16_be() {
        require(2);
        const std::uint16_t value = load_be_u16(data_ + pos_);
        pos_ += 2;
        return value;
    }

    std::uint32_t read_u32_be() {
        require(4);
        const std::uint32_t value = load_be_u32(data_ + pos_);
        pos_ += 4;
        return value;
    }

    std::uint64_t read_u64_be() {
        require(8);
        const std::uint64_t value = load_be_u64(data_ + pos_);
        pos_ += 8;
        return value;
    }

    ByteVector read_bytes(std::size_t count) {
        require(count);
        ByteVector result(data_ + pos_, data_ + pos_ + count);
        pos_ += count;
        return result;
    }

    template <std::size_t N>
    std::array<std::uint8_t, N> read_fixed() {
        require(N);
        std::array<std::uint8_t, N> result{};
        for (std::size_t i = 0; i < N; ++i) {
            result[i] = data_[pos_++];
        }
        return result;
    }

    void skip(std::size_t count) {
        require(count);
        pos_ += count;
    }

private:
    void require(std::size_t count) const {
        if (!has(count)) {
            throw ProtocolError("truncated HDCP23 binary message");
        }
    }

    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_ = 0;
};

class ByteWriter {
public:
    void write_u8(std::uint8_t value) { buffer_.push_back(value); }

    void write_u16_be(std::uint16_t value) {
        std::uint8_t bytes[2];
        store_be_u16(bytes, value);
        write_bytes(bytes, sizeof(bytes));
    }

    void write_u32_be(std::uint32_t value) {
        std::uint8_t bytes[4];
        store_be_u32(bytes, value);
        write_bytes(bytes, sizeof(bytes));
    }

    void write_u64_be(std::uint64_t value) {
        std::uint8_t bytes[8];
        store_be_u64(bytes, value);
        write_bytes(bytes, sizeof(bytes));
    }

    void write_bytes(const std::uint8_t* data, std::size_t size) {
        if (size != 0 && data == nullptr) {
            throw ProtocolError("null byte buffer");
        }
        buffer_.insert(buffer_.end(), data, data + size);
    }

    void write_bytes(const ByteVector& bytes) {
        write_bytes(bytes.data(), bytes.size());
    }

    template <std::size_t N>
    void write_fixed(const std::array<std::uint8_t, N>& value) {
        write_bytes(value.data(), N);
    }

    const ByteVector& data() const { return buffer_; }
    ByteVector take() { return std::move(buffer_); }
    std::size_t size() const { return buffer_.size(); }

private:
    ByteVector buffer_;
};

inline void secure_zero(void* pointer, std::size_t size) {
    if (pointer == nullptr || size == 0) {
        return;
    }
    volatile std::uint8_t* bytes = static_cast<volatile std::uint8_t*>(pointer);
    while (size-- > 0) {
        bytes[size] = 0;
    }
}

inline bool constant_time_equal(const std::uint8_t* left, const std::uint8_t* right, std::size_t length) {
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference |= static_cast<std::uint8_t>(left[i] ^ right[i]);
    }
    return difference == 0;
}

template <std::size_t N>
inline bool constant_time_equal(const std::array<std::uint8_t, N>& left,
                                const std::array<std::uint8_t, N>& right) {
    return constant_time_equal(left.data(), right.data(), N);
}

}  // namespace hdcp23
