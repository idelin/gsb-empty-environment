#include "rdma_guard/wire.hpp"

#include "rdma_guard/byte_order.hpp"

namespace rdma_guard::wire {

const char* parseErrorName(ParseError error) {
    switch (error) {
        case ParseError::None: return "ok";
        case ParseError::FrameTooShort: return "frame too short";
        case ParseError::UdpTruncated: return "UDP datagram truncated";
        case ParseError::UdpLengthInvalid: return "invalid UDP length";
        case ParseError::BthTruncated: return "BTH truncated";
        case ParseError::RethTruncated: return "RETH truncated";
    }
    return "unknown parse error";
}

namespace {

constexpr OpcodeInfo kUnknownOpcode{0xFF, "Unknown/Reserved", MessageClass::Other, false, false};

// Canonical InfiniBand wire opcode table. The 5-bit message type is shared
// across transport classes; bits [7:5] select RC (000), UC (001 -> 0x20),
// UD/RD (010 -> 0x40). Only opcodes relevant to remote memory access carry
// a RETH and are deeply verified.
const OpcodeInfo kOpcodeTable[] = {
    // Reliable Connected (RC), base 0x00
    {0x00, "RC Send First", MessageClass::Send, false},
    {0x01, "RC Send Middle", MessageClass::Send, false},
    {0x02, "RC Send Last", MessageClass::Send, false},
    {0x03, "RC Send Last With Immediate", MessageClass::Send, false},
    {0x04, "RC Send Only", MessageClass::Send, false},
    {0x05, "RC Send Only With Immediate", MessageClass::Send, false},
    {0x06, "RC RDMA Write First", MessageClass::RdmaWriteFirst, true},
    {0x07, "RC RDMA Write Middle", MessageClass::RdmaWriteMiddle, false},
    {0x08, "RC RDMA Write Last", MessageClass::RdmaWriteLast, false},
    {0x09, "RC RDMA Write Last With Immediate", MessageClass::RdmaWriteLast, false},
    {0x0A, "RC RDMA Write Only", MessageClass::RdmaWriteOnly, true},
    {0x0B, "RC RDMA Write Only With Immediate", MessageClass::RdmaWriteOnly, true},
    {0x0C, "RC RDMA Read Request", MessageClass::RdmaReadRequest, true},
    {0x0D, "RC RDMA Read Response First", MessageClass::RdmaReadResponse, false},
    {0x0E, "RC RDMA Read Response Middle", MessageClass::RdmaReadResponse, false},
    {0x0F, "RC RDMA Read Response Last", MessageClass::RdmaReadResponse, false},
    {0x10, "RC RDMA Read Response Only", MessageClass::RdmaReadResponse, false},
    {0x11, "RC Acknowledge", MessageClass::Other, false},
    {0x12, "RC Atomic Acknowledge", MessageClass::AtomicAck, false},
    {0x13, "RC Atomic Compare And Swap", MessageClass::AtomicRequest, true},
    {0x14, "RC Atomic Fetch And Add", MessageClass::AtomicRequest, true},

    // Unreliable Connected (UC), base 0x20 (no read/atomic support)
    {0x20, "UC Send First", MessageClass::Send, false},
    {0x21, "UC Send Middle", MessageClass::Send, false},
    {0x22, "UC Send Last", MessageClass::Send, false},
    {0x23, "UC Send Last With Immediate", MessageClass::Send, false},
    {0x24, "UC Send Only", MessageClass::Send, false},
    {0x25, "UC Send Only With Immediate", MessageClass::Send, false},
    {0x26, "UC RDMA Write First", MessageClass::RdmaWriteFirst, true},
    {0x27, "UC RDMA Write Middle", MessageClass::RdmaWriteMiddle, false},
    {0x28, "UC RDMA Write Last", MessageClass::RdmaWriteLast, false},
    {0x29, "UC RDMA Write Last With Immediate", MessageClass::RdmaWriteLast, false},
    {0x2A, "UC RDMA Write Only", MessageClass::RdmaWriteOnly, true},
    {0x2B, "UC RDMA Write Only With Immediate", MessageClass::RdmaWriteOnly, true},

    // Unreliable Datagram (UD), only Only packets are used; BTH is followed by DETH.
    {0x44, "UD Send Only", MessageClass::Send, false},
    {0x45, "UD Send Only With Immediate", MessageClass::Send, false},

    // RoCE Congestion Notification Packet.
    {0x80, "RoCE CNP", MessageClass::Other, false},
};

void parseBth(const uint8_t* p, BthInfo& bth) {
    bth.opcode = p[kBthOpcodeOffset];
    bth.flags_byte = p[kBthFlagsOffset];
    bth.solicited_event = (bth.flags_byte & 0x80u) != 0;
    bth.migrate_request = (bth.flags_byte & 0x40u) != 0;
    bth.pad_count = static_cast<uint8_t>((bth.flags_byte >> 4) & 0x03u);
    bth.pkey = loadBe16(p + kBthPkeyOffset);
    bth.destination_qp = loadBe24(p + kBthDestQpOffset);
    bth.ack_request = (p[kBthAckOffset] & 0x80u) != 0;
    bth.psn = loadBe24(p + kBthPsnOffset);
}

}  // namespace

OpcodeInfo describeOpcode(uint8_t opcode) {
    for (const OpcodeInfo& info : kOpcodeTable) {
        if (info.opcode == opcode) {
            return info;
        }
    }
    OpcodeInfo unknown = kUnknownOpcode;
    unknown.opcode = opcode;
    return unknown;
}

bool opcodeCarriesReth(uint8_t opcode) {
    return describeOpcode(opcode).carries_reth;
}

uint32_t requiredAccessForOpcode(uint8_t opcode) {
    switch (describeOpcode(opcode).message_class) {
        case MessageClass::RdmaWriteFirst:
        case MessageClass::RdmaWriteOnly:
            return kAccessRemoteWrite;
        case MessageClass::RdmaReadRequest:
            return kAccessRemoteRead;
        case MessageClass::AtomicRequest:
            return kAccessRemoteAtomic;
        default:
            return kAccessNone;
    }
}

bool isMemoryAccessOpcode(uint8_t opcode) {
    return requiredAccessForOpcode(opcode) != kAccessNone;
}

ParseError parsePacket(const uint8_t* frame, size_t length, FrameFormat format,
                       PacketView& out) {
    out = PacketView{};
    out.bytes = frame;
    out.length = length;
    out.format = format;

    const uint8_t* bth = nullptr;

    if (format == FrameFormat::RoceV2Udp) {
        if (frame == nullptr || length < kUdpHeaderBytes) {
            return ParseError::FrameTooShort;
        }
        out.udp.source_port = loadBe16(frame + 0);
        out.udp.destination_port = loadBe16(frame + 2);
        out.udp.length = loadBe16(frame + 4);
        out.udp.checksum = loadBe16(frame + 6);

        if (out.udp.length < kUdpHeaderBytes) {
            return ParseError::UdpLengthInvalid;
        }
        if (static_cast<size_t>(out.udp.length) > length) {
            return ParseError::UdpTruncated;
        }
        out.bth_offset = kUdpHeaderBytes;
        bth = frame + kUdpHeaderBytes;
    } else {
        if (frame == nullptr || length < kBthBytes) {
            return ParseError::FrameTooShort;
        }
        out.bth_offset = 0;
        bth = frame;
    }

    // The BTH itself must fit inside the UDP-declared datagram (or buffer for
    // raw BTH input).
    const size_t available_for_bth =
        (format == FrameFormat::RoceV2Udp)
            ? static_cast<size_t>(out.udp.length) - kUdpHeaderBytes
            : length;
    if (available_for_bth < kBthBytes) {
        return ParseError::BthTruncated;
    }
    if (length - out.bth_offset < kBthBytes) {
        return ParseError::BthTruncated;
    }

    parseBth(bth, out.bth);

    const OpcodeInfo opcode_info = describeOpcode(out.bth.opcode);
    out.payload_offset = out.bth_offset + kBthBytes;

    if (opcode_info.carries_reth) {
        const size_t reth_offset = out.bth_offset + kBthBytes;
        if (length - reth_offset < kRethBytes) {
            return ParseError::RethTruncated;
        }
        const uint8_t* reth = frame + reth_offset;
        out.has_reth = true;
        out.reth_offset = reth_offset;
        out.reth.virtual_address = loadBe64(reth + kRethVaOffset);
        out.reth.rkey = loadBe32(reth + kRethRkeyOffset);
        out.reth.length = loadBe32(reth + kRethLengthOffset);
        out.payload_offset = reth_offset + kRethBytes;
    }

    return ParseError::None;
}

}  // namespace rdma_guard::wire
