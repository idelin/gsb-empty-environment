#ifndef QUIC_GATEWAY_COMMON_HPP
#define QUIC_GATEWAY_COMMON_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace quic_gateway {

using Byte = std::uint8_t;

class ByteView {
public:
    constexpr ByteView() noexcept = default;
    constexpr ByteView(const Byte* data, std::size_t size) noexcept
        : data_(data), size_(size) {}

    template <std::size_t N>
    explicit constexpr ByteView(const std::array<Byte, N>& bytes) noexcept
        : data_(bytes.data()), size_(N) {}

    explicit ByteView(const std::vector<Byte>& bytes) noexcept
        : data_(bytes.data()), size_(bytes.size()) {}

    constexpr const Byte* data() const noexcept { return data_; }
    constexpr std::size_t size() const noexcept { return size_; }
    constexpr bool empty() const noexcept { return size_ == 0; }

    constexpr const Byte* begin() const noexcept { return data_; }
    constexpr const Byte* end() const noexcept {
        return size_ == 0 ? data_ : data_ + size_;
    }

    constexpr const Byte& operator[](std::size_t index) const noexcept {
        return data_[index];
    }

    constexpr ByteView subspan(std::size_t offset,
                               std::size_t length) const noexcept {
        return ByteView(data_ + offset, length);
    }

private:
    const Byte* data_ = nullptr;
    std::size_t size_ = 0;
};

class ConnectionId {
public:
    static constexpr std::size_t kMaxLength = 20;

    ConnectionId() noexcept = default;

    static std::optional<ConnectionId> from_bytes(ByteView bytes) noexcept;

    bool assign(ByteView bytes) noexcept;
    bool valid() const noexcept { return length_ <= kMaxLength; }
    std::size_t size() const noexcept { return length_; }
    bool empty() const noexcept { return length_ == 0; }
    const Byte* data() const noexcept { return bytes_.data(); }
    ByteView view() const noexcept { return ByteView(bytes_.data(), length_); }
    std::vector<Byte> to_vector() const;

    bool operator==(const ConnectionId& other) const noexcept;
    bool operator!=(const ConnectionId& other) const noexcept {
        return !(*this == other);
    }

private:
    std::array<Byte, kMaxLength> bytes_{};
    std::size_t length_ = 0;
};

struct Endpoint {
    enum class Family : std::uint8_t {
        Ipv4 = 4,
        Ipv6 = 6
    };

    Family family = Family::Ipv4;
    std::array<Byte, 16> address{};
    std::uint16_t port = 0;

    static Endpoint ipv4(Byte a, Byte b, Byte c, Byte d,
                         std::uint16_t port) noexcept;
    static Endpoint ipv4(const std::array<Byte, 4>& address,
                         std::uint16_t port) noexcept;
    static Endpoint ipv6(const std::array<Byte, 16>& address,
                         std::uint16_t port) noexcept;

    std::size_t address_size() const noexcept;
    bool valid() const noexcept;

    bool operator==(const Endpoint& other) const noexcept;
    bool operator!=(const Endpoint& other) const noexcept {
        return !(*this == other);
    }
};

std::string to_hex(ByteView bytes);

}  // namespace quic_gateway

#endif
