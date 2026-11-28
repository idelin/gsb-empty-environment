#pragma once

#include "pgp/error.hpp"
#include "pgp/types.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pgp {

enum class PacketTag : std::uint8_t {
    Reserved = 0,
    PublicKeyEncryptedSessionKey = 1,
    Signature = 2,
    SymmetricKeyEncryptedSessionKey = 3,
    OnePassSignature = 4,
    SecretKey = 5,
    PublicKey = 6,
    SecretSubkey = 7,
    CompressedData = 8,
    SymmetricallyEncryptedData = 9,
    Marker = 10,
    LiteralData = 11,
    Trust = 12,
    UserId = 13,
    PublicSubkey = 14,
    UserAttribute = 17,
    SymmetricallyEncryptedIntegrityProtectedData = 18,
    ModificationDetectionCode = 19,
    AeadEncryptedData = 20,
};

[[nodiscard]] const char* to_string(PacketTag tag) noexcept;

[[nodiscard]] bool is_encrypted_packet(PacketTag tag) noexcept;
[[nodiscard]] bool is_partial_body_allowed(PacketTag tag) noexcept;

struct PacketLimits {
    std::uint64_t max_packet_body_size = 64ULL * 1024ULL * 1024ULL;
    std::uint64_t max_stream_body_size = 256ULL * 1024ULL * 1024ULL;
    std::uint32_t max_partial_segments = 1024;
    std::uint32_t max_packets = 65536;
};

struct Packet {
    PacketTag tag = PacketTag::Reserved;
    std::uint8_t raw_tag = 0;
    bool old_format = false;
    bool indeterminate_length = false;
    bool partial_length = false;
    std::uint32_t segment_count = 0;
    std::uint64_t declared_body_size = 0;
    std::size_t stream_offset = 0;
    std::size_t header_size = 0;
    Bytes body;
};

struct PacketStreamResult {
    std::vector<Packet> packets;
    Error error;

    [[nodiscard]] bool ok() const noexcept { return error.ok(); }
};

[[nodiscard]] PacketStreamResult parse_packet_stream(
    ByteView input, const PacketLimits& limits = PacketLimits{});

[[nodiscard]] inline PacketStreamResult parse_packet_stream(
    const Bytes& input, const PacketLimits& limits = PacketLimits{}) {
    return parse_packet_stream(ByteView(input), limits);
}

}  // namespace pgp
