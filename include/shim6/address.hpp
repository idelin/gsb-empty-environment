#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "shim6/bytes.hpp"

namespace shim6 {

struct Ipv6Address {
    std::array<std::uint8_t, 16> bytes{};

    constexpr Ipv6Address() = default;
    explicit Ipv6Address(const std::array<std::uint8_t, 16>& value) : bytes(value) {}
    explicit Ipv6Address(const std::uint8_t (&value)[16]) {
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            bytes[i] = value[i];
        }
    }

    static Ipv6Address fromWords(std::uint16_t w0, std::uint16_t w1, std::uint16_t w2,
                               std::uint16_t w3, std::uint16_t w4, std::uint16_t w5,
                               std::uint16_t w6, std::uint16_t w7);
    static std::optional<Ipv6Address> parse(std::string_view text);

    std::string toString() const;
    bool isUnspecified() const;
    bool isLoopback() const;
    bool operator==(const Ipv6Address& other) const { return bytes == other.bytes; }
    bool operator!=(const Ipv6Address& other) const { return !(*this == other); }
    bool operator<(const Ipv6Address& other) const { return bytes < other.bytes; }
};

struct UlidPair {
    Ipv6Address initiator;
    Ipv6Address responder;

    bool valid() const { return !initiator.isUnspecified() && !responder.isUnspecified(); }
    bool operator==(const UlidPair& other) const {
        return initiator == other.initiator && responder == other.responder;
    }
    bool operator!=(const UlidPair& other) const { return !(*this == other); }
};

using LocatorList = std::vector<Ipv6Address>;

} // namespace shim6
