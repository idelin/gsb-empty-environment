#pragma once

#include "tcp_ao/address.hpp"
#include "tcp_ao/byte_span.hpp"
#include "tcp_ao/crypto.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace tcp_ao {

constexpr uint8_t kTcpAoKind = 29;
constexpr uint8_t kTcpAoMinimumLength = 16;
constexpr uint8_t kTcpAoMacLength = 12;

enum class TcpAoError : uint8_t {
    Ok = 0,
    PacketTooShort,
    InvalidIpHeader,
    IpLengthMismatch,
    UnsupportedIpProtocol,
    UnsupportedIpExtension,
    TruncatedTcpHeader,
    InvalidDataOffset,
    TruncatedOptionLength,
    InvalidOptionLength,
    DuplicateTcpAo,
    TcpAoTooShort,
    TcpAoMacLength,
    MissingTcpAo,
    NoMatchingMkt,
    MacMismatch,
    ReplayDetected,
    SneRollback,
    InvalidDirection,
    InvalidKeyLength,
    InvalidArgument,
    OptionSmuggling,
};

const char* error_to_string(TcpAoError error);

struct TcpOptionInfo {
    uint8_t kind = 0;
    uint8_t length = 0;
    std::size_t offset = 0;
};

struct TcpAoOptionInfo {
    uint8_t kind = kTcpAoKind;
    uint8_t length = 0;
    uint8_t key_id = 0;
    uint8_t rnext_key_id = 0;
    std::size_t option_offset = 0;
    std::size_t mac_offset = 0;
    ByteView mac;
};

struct ParsedPacket {
    ByteView packet;

    uint8_t ip_version = 0;
    uint8_t ip_protocol = 0;
    std::size_t ip_header_length = 0;
    std::size_t ip_total_length = 0;
    std::size_t tcp_offset = 0;
    std::size_t tcp_header_length = 20;
    std::size_t tcp_segment_length = 0;
    std::size_t payload_offset = 0;
    std::size_t payload_length = 0;

    IpAddress source_address;
    IpAddress destination_address;
    uint16_t source_port = 0;
    uint16_t destination_port = 0;
    uint32_t sequence_number = 0;
    uint32_t acknowledgment_number = 0;
    uint8_t data_offset = 5;
    uint8_t flags = 0;
    uint16_t window = 0;
    uint16_t checksum = 0;
    uint16_t urgent_pointer = 0;

    std::vector<TcpOptionInfo> options;
    bool has_ao = false;
    TcpAoOptionInfo ao;

    bool pure_syn() const { return (flags & 0x02U) != 0 && (flags & 0x10U) == 0; }
    bool has_rst() const { return (flags & 0x04U) != 0; }
    bool has_ack() const { return (flags & 0x10U) != 0; }
};

struct ParseResult {
    bool ok = false;
    TcpAoError error = TcpAoError::Ok;
    std::string message;
    ParsedPacket packet;
};

ParseResult parse_ip_tcp_packet(ByteView packet);

// Builds the RFC 5925 Section 5.1 authenticated byte string:
// SNE || IP pseudo-header || canonical TCP header/options/payload.
std::vector<uint8_t> build_mac_message(const ParsedPacket& packet, uint32_t sne,
                                       bool include_other_options);

std::array<uint8_t, kTcpAoMacLength> compute_tcp_ao_mac(const ParsedPacket& packet,
                                                        ByteView traffic_key,
                                                        MacAlgorithm algorithm,
                                                        uint32_t sne,
                                                        bool include_other_options);

// Parses a mutable IP packet containing a TCP-AO option whose MAC field is
// present, computes the MAC and writes it back into the option.
void sign_tcp_ao_packet_in_place(std::vector<uint8_t>& packet, ByteView traffic_key,
                                 MacAlgorithm algorithm, uint32_t sne,
                                 bool include_other_options);

// Calculates the ordinary IPv4/IPv6 TCP checksum over the packet. The TCP
// checksum field in the supplied TCP segment is not modified.
uint16_t compute_tcp_checksum(const ParsedPacket& packet);

} // namespace tcp_ao
