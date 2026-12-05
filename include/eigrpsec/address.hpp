// eigrpsec/address.hpp - Source address binding domain (IPv4 4 bytes / IPv6 16 bytes).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace eigrpsec {

enum class AddressFamily { IPv4, IPv6 };

// Canonical network-layer source address. IPv4 addresses are stored in the
// first four octets of `octets`; IPv6 addresses use all sixteen.
class IpAddress {
public:
    IpAddress() = default;

    static IpAddress ipv4(const std::array<uint8_t, 4>& bytes);
    static IpAddress ipv4(uint32_t addressInNetworkOrder);
    static IpAddress ipv6(const std::array<uint8_t, 16>& bytes);
    static std::optional<IpAddress> parse(const std::string& text);

    AddressFamily family() const { return family_; }
    std::size_t size() const { return family_ == AddressFamily::IPv4 ? 4u : 16u; }
    const uint8_t* data() const { return octets_.data(); }
    const std::array<uint8_t, 16>& octets() const { return octets_; }

    std::string toString() const;

    bool operator==(const IpAddress& other) const;
    bool operator!=(const IpAddress& other) const { return !(*this == other); }
    bool operator<(const IpAddress& other) const;

private:
    AddressFamily family_ = AddressFamily::IPv4;
    std::array<uint8_t, 16> octets_{};
};

} // namespace eigrpsec
