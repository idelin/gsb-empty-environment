#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "tcg_opal/types.hpp"

namespace tcg::opal {

// Wire sizes defined by TCG Storage Architecture Core v2.01 and the
// TCG Opal Family Test Cases (ComPacket header = 20, Packet header = 24,
// SubPacket header = 8).
constexpr std::size_t kComPacketHeaderSize = 20;
constexpr std::size_t kPacketHeaderSize = 24;
constexpr std::size_t kSubPacketHeaderSize = 8;

// Static ComIDs allocated by the TCG storage specifications.
constexpr std::uint16_t kOpalDiscoveryComId = 0x0001;
constexpr std::uint16_t kTperResetComId = 0x0004;

constexpr Byte kSubPacketKindData = 0x00;

// Parsed / to-be-encoded ComPacket header fields. The leading 32-bit Reserved
// field is part of the on-wire ComPacket header (all zero on transmission).
struct ComPacketFields {
    std::uint32_t reserved = 0;
    std::uint16_t comId = kOpalDiscoveryComId;
    std::uint16_t comIdExtension = 0;
    std::uint32_t outstandingData = 0;
    std::uint32_t minTransfer = 0;
    // Length of the Packet payload; filled by the builder.
    std::uint32_t length = 0;
};

struct PacketFields {
    std::uint32_t tperSessionNumber = 0;
    std::uint32_t hostSessionNumber = 0;
    std::uint32_t sequenceNumber = 0;
    std::uint16_t reserved = 0;
    std::uint16_t ackType = 0;
    std::uint32_t acknowledgement = 0;
    // Length of the SubPacket + padding payload; filled by the builder.
    std::uint32_t length = 0;
};

struct SubPacketFields {
    Byte kind = kSubPacketKindData;
    std::array<Byte, 3> reserved{0, 0, 0};
    // Length of the token stream payload; filled by the builder.
    std::uint32_t length = 0;
};

struct ParsedComPacket {
    ComPacketFields com;
    PacketFields packet;
    SubPacketFields sub;
    // Token stream inside the SubPacket (borrows from the input buffer).
    ByteView tokens;
    // Complete Packet payload (SubPacket header + tokens + padding).
    ByteView packetPayload;
    // Complete ComPacket payload (the encoded Packet).
    ByteView packetBytes;
};

// Strict structural parse of a complete ComPacket. `strict` enforces the
// spec invariants that forged streams commonly violate: zero reserved fields,
// four-byte length alignment and zero padding bytes.
Result<ParsedComPacket> parseComPacket(ByteView buffer, bool strict = true);

// Encoders. Length fields and 4-byte padding are computed automatically.
std::vector<Byte> buildSubPacket(ByteView tokens, Byte kind = kSubPacketKindData);
std::vector<Byte> buildPacket(const PacketFields& fields, ByteView subPacket);
std::vector<Byte> buildComPacket(const ComPacketFields& fields, ByteView packet);

// One-shot layered builder: tokens -> SubPacket -> Packet -> ComPacket.
std::vector<Byte> buildLayeredComPacket(std::uint16_t comId,
                                        const PacketFields& packetFields,
                                        ByteView tokens);

} // namespace tcg::opal
