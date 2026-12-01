#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace maglev {

enum class IpFamily : std::uint8_t {
    IPv4 = 4,
    IPv6 = 6,
};

struct IpAddress {
    IpFamily family{IpFamily::IPv4};
    std::array<std::uint8_t, 16> bytes{};

    [[nodiscard]] static IpAddress v4(
        const std::array<std::uint8_t, 4>& octets) noexcept {
        IpAddress address;
        address.family = IpFamily::IPv4;
        for (std::size_t index = 0; index < octets.size(); ++index) {
            address.bytes[index] = octets[index];
        }
        return address;
    }

    [[nodiscard]] static IpAddress v6(
        const std::array<std::uint8_t, 16>& octets) noexcept {
        IpAddress address;
        address.family = IpFamily::IPv6;
        address.bytes = octets;
        return address;
    }

    [[nodiscard]] bool is_ipv4() const noexcept {
        return family == IpFamily::IPv4;
    }

    [[nodiscard]] bool is_ipv6() const noexcept {
        return family == IpFamily::IPv6;
    }

    friend bool operator==(const IpAddress& lhs,
                           const IpAddress& rhs) noexcept {
        if (lhs.family != rhs.family) {
            return false;
        }
        const std::size_t byte_count = lhs.is_ipv4() ? 4U : 16U;
        for (std::size_t index = 0; index < byte_count; ++index) {
            if (lhs.bytes[index] != rhs.bytes[index]) {
                return false;
            }
        }
        return true;
    }

    friend bool operator!=(const IpAddress& lhs,
                           const IpAddress& rhs) noexcept {
        return !(lhs == rhs);
    }
};

struct FlowKey {
    IpAddress source;
    IpAddress destination;
    std::uint16_t source_port{0};
    std::uint16_t destination_port{0};
    std::uint8_t protocol{6};

    [[nodiscard]] static FlowKey tcp_v4(
        const std::array<std::uint8_t, 4>& source_address,
        const std::array<std::uint8_t, 4>& destination_address,
        std::uint16_t source_port,
        std::uint16_t destination_port) noexcept {
        FlowKey key;
        key.source = IpAddress::v4(source_address);
        key.destination = IpAddress::v4(destination_address);
        key.source_port = source_port;
        key.destination_port = destination_port;
        key.protocol = 6;
        return key;
    }

    [[nodiscard]] static FlowKey tcp_v6(
        const std::array<std::uint8_t, 16>& source_address,
        const std::array<std::uint8_t, 16>& destination_address,
        std::uint16_t source_port,
        std::uint16_t destination_port) noexcept {
        FlowKey key;
        key.source = IpAddress::v6(source_address);
        key.destination = IpAddress::v6(destination_address);
        key.source_port = source_port;
        key.destination_port = destination_port;
        key.protocol = 6;
        return key;
    }

    friend bool operator==(const FlowKey& lhs, const FlowKey& rhs) noexcept {
        return lhs.source == rhs.source &&
               lhs.destination == rhs.destination &&
               lhs.source_port == rhs.source_port &&
               lhs.destination_port == rhs.destination_port &&
               lhs.protocol == rhs.protocol;
    }

    friend bool operator!=(const FlowKey& lhs, const FlowKey& rhs) noexcept {
        return !(lhs == rhs);
    }
};

struct TcpFlags {
    bool syn{false};
    bool ack{false};
    bool fin{false};
    bool rst{false};

    [[nodiscard]] static TcpFlags new_syn() noexcept {
        TcpFlags flags;
        flags.syn = true;
        return flags;
    }

    [[nodiscard]] static TcpFlags established() noexcept {
        TcpFlags flags;
        flags.ack = true;
        return flags;
    }

    [[nodiscard]] static TcpFlags finish() noexcept {
        TcpFlags flags;
        flags.ack = true;
        flags.fin = true;
        return flags;
    }

    [[nodiscard]] static TcpFlags reset() noexcept {
        TcpFlags flags;
        flags.rst = true;
        flags.ack = true;
        return flags;
    }
};

[[nodiscard]] std::size_t flow_key_hash(const FlowKey& key) noexcept;

struct FlowKeyHash {
    [[nodiscard]] std::size_t operator()(const FlowKey& key) const noexcept {
        return flow_key_hash(key);
    }
};

}  // namespace maglev
