#include "quic_gateway/common.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace quic_gateway {

std::optional<ConnectionId> ConnectionId::from_bytes(ByteView bytes) noexcept {
    ConnectionId cid;
    if (!cid.assign(bytes)) {
        return std::nullopt;
    }
    return cid;
}

bool ConnectionId::assign(ByteView bytes) noexcept {
    if (bytes.size() > kMaxLength) {
        return false;
    }
    bytes_.fill(0);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        bytes_[i] = bytes[i];
    }
    length_ = bytes.size();
    return true;
}

std::vector<Byte> ConnectionId::to_vector() const {
    return std::vector<Byte>(bytes_.begin(),
                             bytes_.begin() + static_cast<std::ptrdiff_t>(length_));
}

bool ConnectionId::operator==(const ConnectionId& other) const noexcept {
    if (length_ != other.length_) {
        return false;
    }
    for (std::size_t i = 0; i < length_; ++i) {
        if (bytes_[i] != other.bytes_[i]) {
            return false;
        }
    }
    return true;
}

Endpoint Endpoint::ipv4(Byte a, Byte b, Byte c, Byte d,
                        std::uint16_t port) noexcept {
    std::array<Byte, 4> address{{a, b, c, d}};
    return ipv4(address, port);
}

Endpoint Endpoint::ipv4(const std::array<Byte, 4>& address,
                        std::uint16_t port) noexcept {
    Endpoint endpoint;
    endpoint.family = Family::Ipv4;
    endpoint.address[0] = address[0];
    endpoint.address[1] = address[1];
    endpoint.address[2] = address[2];
    endpoint.address[3] = address[3];
    endpoint.port = port;
    return endpoint;
}

Endpoint Endpoint::ipv6(const std::array<Byte, 16>& address,
                        std::uint16_t port) noexcept {
    Endpoint endpoint;
    endpoint.family = Family::Ipv6;
    endpoint.address = address;
    endpoint.port = port;
    return endpoint;
}

std::size_t Endpoint::address_size() const noexcept {
    return family == Family::Ipv6 ? 16U : 4U;
}

bool Endpoint::valid() const noexcept {
    if (family != Family::Ipv4 && family != Family::Ipv6) {
        return false;
    }
    if (family == Family::Ipv4) {
        for (std::size_t i = 4; i < address.size(); ++i) {
            if (address[i] != 0) {
                return false;
            }
        }
    }
    return true;
}

bool Endpoint::operator==(const Endpoint& other) const noexcept {
    if (family != other.family || port != other.port) {
        return false;
    }
    const std::size_t count = address_size();
    for (std::size_t i = 0; i < count; ++i) {
        if (address[i] != other.address[i]) {
            return false;
        }
    }
    return true;
}

std::string to_hex(ByteView bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string output;
    output.reserve(bytes.size() * 2U);
    for (const Byte value : bytes) {
        output.push_back(kHex[(static_cast<std::size_t>(value) >> 4U) & 0x0fU]);
        output.push_back(kHex[static_cast<std::size_t>(value) & 0x0fU]);
    }
    return output;
}

}  // namespace quic_gateway
