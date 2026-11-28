#ifndef SRV6_ADDRESS_HPP
#define SRV6_ADDRESS_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace srv6 {

class Ipv6Address {
public:
    std::array<std::uint8_t, 16> data{};

    Ipv6Address() = default;
    explicit Ipv6Address(const std::array<std::uint8_t, 16>& raw) : data(raw) {}

    static Ipv6Address fromBytes(const std::uint8_t* p) noexcept;
    void writeTo(std::uint8_t* p) const noexcept;

    static bool parse(std::string_view text, Ipv6Address& out);
    std::string toString() const;

    bool isZero() const noexcept;
    bool matchesPrefix(const Ipv6Address& prefix, unsigned prefix_len) const noexcept;

    const std::uint8_t* bytes() const noexcept { return data.data(); }
    std::uint8_t* bytes() noexcept { return data.data(); }
};

bool operator==(const Ipv6Address& a, const Ipv6Address& b) noexcept;
bool operator!=(const Ipv6Address& a, const Ipv6Address& b) noexcept;
bool operator<(const Ipv6Address& a, const Ipv6Address& b) noexcept;

class Ipv4Address {
public:
    std::array<std::uint8_t, 4> data{};

    Ipv4Address() = default;
    explicit Ipv4Address(const std::array<std::uint8_t, 4>& raw) : data(raw) {}

    static Ipv4Address fromBytes(const std::uint8_t* p) noexcept;
    void writeTo(std::uint8_t* p) const noexcept;

    static bool parse(std::string_view text, Ipv4Address& out);
    std::string toString() const;

    bool matchesPrefix(const Ipv4Address& prefix, unsigned prefix_len) const noexcept;

    const std::uint8_t* bytes() const noexcept { return data.data(); }
    std::uint8_t* bytes() noexcept { return data.data(); }
};

bool operator==(const Ipv4Address& a, const Ipv4Address& b) noexcept;
bool operator!=(const Ipv4Address& a, const Ipv4Address& b) noexcept;
bool operator<(const Ipv4Address& a, const Ipv4Address& b) noexcept;

}  // namespace srv6

#endif  // SRV6_ADDRESS_HPP
