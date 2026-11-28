#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace mptcp {

/// Non-owning view over a byte buffer.  The library never retains a ByteView
/// beyond the call that receives it; callers may therefore use stack buffers,
/// packet fragments, or vectors without copying first.
struct ByteView {
    const std::uint8_t* data_ptr = nullptr;
    std::size_t size_bytes = 0;

    constexpr ByteView() noexcept = default;
    constexpr ByteView(const std::uint8_t* ptr, std::size_t count) noexcept
        : data_ptr(ptr), size_bytes(count) {}
    ByteView(const std::vector<std::uint8_t>& bytes) noexcept
        : data_ptr(bytes.data()), size_bytes(bytes.size()) {}
    explicit ByteView(std::string_view text) noexcept
        : data_ptr(reinterpret_cast<const std::uint8_t*>(text.data())),
          size_bytes(text.size()) {}

    [[nodiscard]] constexpr bool empty() const noexcept { return size_bytes == 0; }
    [[nodiscard]] constexpr const std::uint8_t* begin() const noexcept { return data_ptr; }
    [[nodiscard]] constexpr const std::uint8_t* end() const noexcept {
        return data_ptr == nullptr ? nullptr : data_ptr + size_bytes;
    }
    [[nodiscard]] constexpr std::uint8_t operator[](std::size_t index) const noexcept {
        return data_ptr[index];
    }

    [[nodiscard]] std::vector<std::uint8_t> to_vector() const {
        if (size_bytes == 0) {
            return {};
        }
        return std::vector<std::uint8_t>(data_ptr, data_ptr + size_bytes);
    }
};

inline ByteView view_of(const std::vector<std::uint8_t>& bytes) noexcept {
    return ByteView(bytes);
}

inline ByteView view_of(std::string_view text) noexcept {
    return ByteView(text);
}

/// RFC 1982 style serial-number comparison for the 64-bit DSN space.
/// The result is -1, 0, or 1.  MPTCP connections cannot legitimately move
/// more than 2^63 data sequence numbers without wrapping, so this is safe for
/// the lifetime of a connection.
[[nodiscard]] constexpr int sequence_compare(std::uint64_t lhs,
                                             std::uint64_t rhs) noexcept {
    if (lhs == rhs) {
        return 0;
    }
    const std::int64_t difference = static_cast<std::int64_t>(lhs - rhs);
    return difference < 0 ? -1 : 1;
}

[[nodiscard]] constexpr bool sequence_less(std::uint64_t lhs,
                                           std::uint64_t rhs) noexcept {
    return sequence_compare(lhs, rhs) < 0;
}

}  // namespace mptcp
