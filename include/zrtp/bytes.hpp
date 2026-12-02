#ifndef ZRTP_BYTES_HPP
#define ZRTP_BYTES_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

namespace zrtp {

class ByteView {
public:
    ByteView() noexcept = default;
    ByteView(const std::uint8_t* data, std::size_t size) noexcept
        : data_(data), size_(size) {}

    template <typename Allocator>
    ByteView(const std::vector<std::uint8_t, Allocator>& bytes) noexcept
        : data_(bytes.data()), size_(bytes.size()) {}

    template <std::size_t N>
    ByteView(const std::array<std::uint8_t, N>& bytes) noexcept
        : data_(bytes.data()), size_(bytes.size()) {}

    ByteView(const std::string& bytes) noexcept
        : data_(reinterpret_cast<const std::uint8_t*>(bytes.data())),
          size_(bytes.size()) {}

    const std::uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }
    const std::uint8_t* begin() const noexcept { return data_; }
    const std::uint8_t* end() const noexcept { return data_ + size_; }

    const std::uint8_t& operator[](std::size_t index) const noexcept {
        return data_[index];
    }

    ByteView subview(std::size_t offset, std::size_t count) const noexcept {
        if (offset > size_ || count > size_ - offset) {
            return ByteView();
        }
        return ByteView(data_ + offset, count);
    }

    ByteView first(std::size_t count) const noexcept {
        return subview(0, count);
    }

    ByteView drop(std::size_t count) const noexcept {
        if (count > size_) {
            return ByteView();
        }
        return ByteView(data_ + count, size_ - count);
    }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

using Bytes = std::vector<std::uint8_t>;
using Digest = std::array<std::uint8_t, 32>;
using Mac = std::array<std::uint8_t, 8>;
using Zid = std::array<std::uint8_t, 12>;

inline std::uint16_t read_be16(ByteView bytes, std::size_t offset,
                              bool* ok = nullptr) noexcept {
    if (offset + 2 > bytes.size()) {
        if (ok) *ok = false;
        return 0;
    }
    const std::uint16_t value =
        static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[offset]) << 8) |
                                   bytes[offset + 1]);
    if (ok) *ok = true;
    return value;
}

inline std::uint32_t read_be32(ByteView bytes, std::size_t offset,
                              bool* ok = nullptr) noexcept {
    if (offset + 4 > bytes.size()) {
        if (ok) *ok = false;
        return 0;
    }
    const std::uint32_t value =
        (static_cast<std::uint32_t>(bytes[offset]) << 24) |
        (static_cast<std::uint32_t>(bytes[offset + 1]) << 16) |
        (static_cast<std::uint32_t>(bytes[offset + 2]) << 8) |
        static_cast<std::uint32_t>(bytes[offset + 3]);
    if (ok) *ok = true;
    return value;
}

inline std::uint64_t read_be64(ByteView bytes, std::size_t offset,
                              bool* ok = nullptr) noexcept {
    if (offset + 8 > bytes.size()) {
        if (ok) *ok = false;
        return 0;
    }
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        value = (value << 8) | bytes[offset + i];
    }
    if (ok) *ok = true;
    return value;
}

inline void append_be16(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}

inline void append_be32(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 24));
    out.push_back(static_cast<std::uint8_t>(value >> 16));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}

template <typename Container>
inline void append_bytes(Bytes& out, const Container& bytes) {
    out.insert(out.end(), bytes.begin(), bytes.end());
}

inline void append_bytes(Bytes& out, ByteView bytes) {
    out.insert(out.end(), bytes.begin(), bytes.end());
}

inline bool constant_time_equal(ByteView lhs, ByteView rhs) noexcept {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < lhs.size(); ++i) {
        difference = static_cast<std::uint8_t>(difference | (lhs[i] ^ rhs[i]));
    }
    return difference == 0;
}

template <std::size_t N>
inline bool constant_time_equal(const std::array<std::uint8_t, N>& lhs,
                                const std::array<std::uint8_t, N>& rhs) noexcept {
    return constant_time_equal(ByteView(lhs), ByteView(rhs));
}

template <std::size_t N>
inline bool constant_time_equal(ByteView lhs,
                                const std::array<std::uint8_t, N>& rhs) noexcept {
    return constant_time_equal(lhs, ByteView(rhs));
}

template <std::size_t N>
inline bool constant_time_equal(const std::array<std::uint8_t, N>& lhs,
                                ByteView rhs) noexcept {
    return constant_time_equal(ByteView(lhs), rhs);
}

std::string bytes_to_hex(ByteView bytes);

template <std::size_t N>
ByteView view_of(const std::array<std::uint8_t, N>& value) noexcept {
    return ByteView(value);
}

}  // namespace zrtp

#endif  // ZRTP_BYTES_HPP
