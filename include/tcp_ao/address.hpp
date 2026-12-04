#pragma once

#include "tcp_ao/crypto.hpp"
#include "tcp_ao/byte_span.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace tcp_ao {

enum class Direction : uint8_t {
    Send = 0,
    Receive = 1,
};

struct IpAddress {
    uint8_t version = 4;
    std::array<uint8_t, 16> bytes{};

    bool operator==(const IpAddress& other) const {
        if (version != other.version) {
            return false;
        }
        const std::size_t length = version == 4 ? 4 : 16;
        for (std::size_t i = 0; i < length; ++i) {
            if (bytes[i] != other.bytes[i]) {
                return false;
            }
        }
        return true;
    }

    bool operator!=(const IpAddress& other) const { return !(*this == other); }
};

IpAddress make_ipv4(uint32_t address);
IpAddress make_ipv4(const uint8_t address[4]);
IpAddress make_ipv6(const uint8_t address[16]);

struct FlowTuple {
    IpAddress local_address;
    IpAddress remote_address;
    uint16_t local_port = 0;
    uint16_t remote_port = 0;
};

struct IsnPair {
    uint32_t local_isn = 0;
    uint32_t remote_isn = 0;
};

struct TrafficKeys {
    std::vector<uint8_t> send_syn;
    std::vector<uint8_t> receive_syn;
    std::vector<uint8_t> send_other;
    std::vector<uint8_t> receive_other;
};

std::vector<uint8_t> build_kdf_context(const IpAddress& source_address,
                                       const IpAddress& destination_address,
                                       uint16_t source_port,
                                       uint16_t destination_port,
                                       uint32_t source_isn,
                                       uint32_t destination_isn);

TrafficKeys derive_traffic_keys(const FlowTuple& flow, const IsnPair& isns,
                                MacAlgorithm algorithm, ByteView master_key);

const std::vector<uint8_t>& select_traffic_key(const TrafficKeys& keys, Direction direction,
                                               bool pure_syn);

} // namespace tcp_ao
