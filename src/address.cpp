#include "tcp_ao/address.hpp"

#include <stdexcept>

namespace tcp_ao {

IpAddress make_ipv4(uint32_t address) {
    IpAddress result;
    result.version = 4;
    write_be32(result.bytes.data(), address);
    return result;
}

IpAddress make_ipv4(const uint8_t address[4]) {
    IpAddress result;
    result.version = 4;
    std::copy(address, address + 4, result.bytes.begin());
    return result;
}

IpAddress make_ipv6(const uint8_t address[16]) {
    IpAddress result;
    result.version = 6;
    std::copy(address, address + 16, result.bytes.begin());
    return result;
}

std::vector<uint8_t> build_kdf_context(const IpAddress& source_address,
                                       const IpAddress& destination_address,
                                       uint16_t source_port,
                                       uint16_t destination_port,
                                       uint32_t source_isn,
                                       uint32_t destination_isn) {
    if (source_address.version != destination_address.version ||
        (source_address.version != 4 && source_address.version != 6)) {
        throw std::invalid_argument("TCP-AO KDF context requires matching IPv4 or IPv6 addresses");
    }

    const std::size_t address_length = source_address.version == 4 ? 4 : 16;
    std::vector<uint8_t> context;
    context.reserve(address_length * 2 + 8);
    context.insert(context.end(), source_address.bytes.begin(),
                   source_address.bytes.begin() + address_length);
    context.insert(context.end(), destination_address.bytes.begin(),
                   destination_address.bytes.begin() + address_length);

    const std::size_t port_offset = context.size();
    context.resize(port_offset + 4);
    write_be16(context.data() + port_offset, source_port);
    write_be16(context.data() + port_offset + 2, destination_port);

    const std::size_t isn_offset = context.size();
    context.resize(isn_offset + 8);
    write_be32(context.data() + isn_offset, source_isn);
    write_be32(context.data() + isn_offset + 4, destination_isn);
    return context;
}

TrafficKeys derive_traffic_keys(const FlowTuple& flow, const IsnPair& isns,
                                MacAlgorithm algorithm, ByteView master_key) {
    TrafficKeys keys;

    const auto send_syn_context = build_kdf_context(
        flow.local_address, flow.remote_address, flow.local_port, flow.remote_port,
        isns.local_isn, 0);
    keys.send_syn = derive_rfc5926_traffic_key(algorithm, master_key,
                                               ByteView(send_syn_context));

    const auto receive_syn_context = build_kdf_context(
        flow.remote_address, flow.local_address, flow.remote_port, flow.local_port,
        isns.remote_isn, 0);
    keys.receive_syn = derive_rfc5926_traffic_key(algorithm, master_key,
                                                   ByteView(receive_syn_context));

    const auto send_other_context = build_kdf_context(
        flow.local_address, flow.remote_address, flow.local_port, flow.remote_port,
        isns.local_isn, isns.remote_isn);
    keys.send_other = derive_rfc5926_traffic_key(algorithm, master_key,
                                                 ByteView(send_other_context));

    const auto receive_other_context = build_kdf_context(
        flow.remote_address, flow.local_address, flow.remote_port, flow.local_port,
        isns.remote_isn, isns.local_isn);
    keys.receive_other = derive_rfc5926_traffic_key(algorithm, master_key,
                                                   ByteView(receive_other_context));
    return keys;
}

const std::vector<uint8_t>& select_traffic_key(const TrafficKeys& keys, Direction direction,
                                               bool pure_syn) {
    if (direction == Direction::Send) {
        return pure_syn ? keys.send_syn : keys.send_other;
    }
    return pure_syn ? keys.receive_syn : keys.receive_other;
}

} // namespace tcp_ao
