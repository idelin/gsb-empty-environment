#pragma once

#include "rdma_guard/types.hpp"

#include <cstddef>
#include <cstdint>

namespace rdma_guard::wire {

inline constexpr size_t kUdpHeaderBytes = 8;
inline constexpr size_t kBthBytes = 12;
inline constexpr size_t kRethBytes = 16;

// BTH byte offsets (see InfiniBand Architecture Specification, BTH layout).
inline constexpr size_t kBthOpcodeOffset = 0;
inline constexpr size_t kBthFlagsOffset = 1;
inline constexpr size_t kBthPkeyOffset = 2;
inline constexpr size_t kBthDestQpOffset = 5;
inline constexpr size_t kBthAckOffset = 8;
inline constexpr size_t kBthPsnOffset = 9;

// RETH field offsets.
inline constexpr size_t kRethVaOffset = 0;
inline constexpr size_t kRethRkeyOffset = 8;
inline constexpr size_t kRethLengthOffset = 12;

struct UdpHeader {
    uint16_t source_port = 0;
    uint16_t destination_port = 0;
    uint16_t length = 0;   // UDP header + payload
    uint16_t checksum = 0;
};

struct BthInfo {
    uint8_t opcode = 0;
    uint8_t flags_byte = 0;
    bool solicited_event = false;  // byte 1, bit 7
    bool migrate_request = false;   // byte 1, bit 6
    uint8_t pad_count = 0;         // byte 1, bits 5..4
    uint16_t pkey = 0;
    uint32_t destination_qp = 0;   // 24 bit
    bool ack_request = false;       // byte 8, bit 7
    uint32_t psn = 0;              // 24 bit
};

struct RethInfo {
    uint64_t virtual_address = 0;
    uint32_t rkey = 0;
    uint32_t length = 0;
};

// Zero-copy view into the caller-owned frame buffer. The buffer must remain
// valid for the lifetime of the PacketView.
struct PacketView {
    FrameFormat format = FrameFormat::RoceV2Udp;
    const uint8_t* bytes = nullptr;
    size_t length = 0;
    size_t bth_offset = 0;

    UdpHeader udp{};
    BthInfo bth{};

    bool has_reth = false;
    size_t reth_offset = 0;
    RethInfo reth{};

    // Offset of the first transport payload byte (after BTH and, when
    // present, RETH). Includes any trailing IETH/padding bytes.
    size_t payload_offset = 0;
};

enum class ParseError : uint8_t {
    None = 0,
    FrameTooShort,        // cannot even hold the UDP/BTH fixed prefix
    UdpTruncated,         // UDP length field exceeds the available buffer
    UdpLengthInvalid,     // UDP length field is smaller than the UDP header
    BthTruncated,         // buffer ends inside the BTH
    RethTruncated,        // opcode requires RETH but the buffer ends early
};

const char* parseErrorName(ParseError error);

// Parses a RoCEv2 UDP frame (format == RoceV2Udp, frame starts at UDP header)
// or a raw BTH frame (format == Bth). Returns ParseError::None on success and
// fills `out`. The UDP length consistency check is left to the verifier policy.
ParseError parsePacket(const uint8_t* frame, size_t length, FrameFormat format,
                       PacketView& out);

// High-level message class derived from the wire opcode.
enum class MessageClass : uint8_t {
    Other = 0,
    Send,
    RdmaWriteFirst,    // 0x06 / 0x26: RETH present, starts a multi-packet write
    RdmaWriteMiddle,   // 0x07 / 0x27
    RdmaWriteLast,     // 0x08/0x09 / 0x28/0x29
    RdmaWriteOnly,     // 0x0A/0x0B / 0x2A/0x2B: RETH present, single packet
    RdmaReadRequest,   // 0x0C: RETH present
    RdmaReadResponse,  // 0x0D..0x11
    AtomicRequest,     // 0x13 Compare&Swap / 0x14 Fetch&Add: RETH present
    AtomicAck,         // 0x12
};

struct OpcodeInfo {
    uint8_t opcode;
    const char* name;
    MessageClass message_class;
    bool carries_reth;
    bool known = true;
};

OpcodeInfo describeOpcode(uint8_t opcode);
bool opcodeCarriesReth(uint8_t opcode);

// Access bit required by a memory-access opcode (0 for non-memory opcodes).
uint32_t requiredAccessForOpcode(uint8_t opcode);

// True for opcodes that initiate a remote memory access and carry RETH.
bool isMemoryAccessOpcode(uint8_t opcode);

}  // namespace rdma_guard::wire
