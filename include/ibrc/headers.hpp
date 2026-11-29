#pragma once

#include <cstddef>
#include <cstdint>

#include "ibrc/bytes.hpp"
#include "ibrc/psn.hpp"
#include "ibrc/types.hpp"

namespace ibrc {

inline constexpr std::size_t kBthSize = 12;
inline constexpr std::size_t kAethSize = 4;
inline constexpr std::size_t kRethSize = 16;
inline constexpr std::size_t kAtomicEthSize = 16;

// Reliable Connection opcodes (IBA table 96 / RoCEv2 RC subset).
inline constexpr std::uint8_t kOpSendFirst = 0x00;
inline constexpr std::uint8_t kOpSendMiddle = 0x01;
inline constexpr std::uint8_t kOpSendLast = 0x02;
inline constexpr std::uint8_t kOpSendLastImm = 0x03;
inline constexpr std::uint8_t kOpSendOnly = 0x04;
inline constexpr std::uint8_t kOpSendOnlyImm = 0x05;
inline constexpr std::uint8_t kOpWriteFirst = 0x06;
inline constexpr std::uint8_t kOpWriteMiddle = 0x07;
inline constexpr std::uint8_t kOpWriteLast = 0x08;
inline constexpr std::uint8_t kOpWriteLastImm = 0x09;
inline constexpr std::uint8_t kOpWriteOnly = 0x0A;
inline constexpr std::uint8_t kOpWriteOnlyImm = 0x0B;
inline constexpr std::uint8_t kOpReadRequest = 0x0C;
inline constexpr std::uint8_t kOpReadResponseFirst = 0x0D;
inline constexpr std::uint8_t kOpReadResponseMiddle = 0x0E;
inline constexpr std::uint8_t kOpReadResponseLast = 0x0F;
inline constexpr std::uint8_t kOpReadResponseLastImm = 0x10;
inline constexpr std::uint8_t kOpReadResponseOnly = 0x11;
inline constexpr std::uint8_t kOpReadResponseOnlyImm = 0x12;
inline constexpr std::uint8_t kOpAtomicAck = 0x13;
inline constexpr std::uint8_t kOpAtomicCompareSwap = 0x14;
inline constexpr std::uint8_t kOpAtomicFetchAdd = 0x15;
inline constexpr std::uint8_t kOpAcknowledge = 0x1F;

enum class MessageFamily : std::uint8_t {
    Send,
    Write,
    ReadRequest,
    ReadResponse,
    Atomic,
    Acknowledge,
    Unknown,
};

enum class PacketKind : std::uint8_t {
    First,
    Middle,
    Last,
    LastWithImmediate,
    Only,
    OnlyWithImmediate,
    ReadRequest,
    AtomicRequest,
    AtomicAck,
    Acknowledge,
    Unknown,
};

inline MessageFamily opcode_family(std::uint8_t opcode) noexcept {
    if (opcode <= kOpSendOnlyImm) {
        return MessageFamily::Send;
    }
    if (opcode >= kOpWriteFirst && opcode <= kOpWriteOnlyImm) {
        return MessageFamily::Write;
    }
    if (opcode == kOpReadRequest) {
        return MessageFamily::ReadRequest;
    }
    if (opcode >= kOpReadResponseFirst && opcode <= kOpReadResponseOnlyImm) {
        return MessageFamily::ReadResponse;
    }
    if (opcode == kOpAtomicAck) {
        return MessageFamily::Atomic;
    }
    if (opcode == kOpAtomicCompareSwap || opcode == kOpAtomicFetchAdd) {
        return MessageFamily::Atomic;
    }
    if (opcode == kOpAcknowledge) {
        return MessageFamily::Acknowledge;
    }
    return MessageFamily::Unknown;
}

inline PacketKind opcode_kind(std::uint8_t opcode) noexcept {
    switch (opcode) {
        case kOpReadRequest:
            return PacketKind::ReadRequest;
        case kOpAtomicAck:
            return PacketKind::AtomicAck;
        case kOpAtomicCompareSwap:
        case kOpAtomicFetchAdd:
            return PacketKind::AtomicRequest;
        case kOpAcknowledge:
            return PacketKind::Acknowledge;
        case kOpSendFirst:
        case kOpWriteFirst:
        case kOpReadResponseFirst:
            return PacketKind::First;
        case kOpSendMiddle:
        case kOpWriteMiddle:
        case kOpReadResponseMiddle:
            return PacketKind::Middle;
        case kOpSendLast:
        case kOpWriteLast:
        case kOpReadResponseLast:
            return PacketKind::Last;
        case kOpSendLastImm:
        case kOpWriteLastImm:
        case kOpReadResponseLastImm:
            return PacketKind::LastWithImmediate;
        case kOpSendOnly:
        case kOpWriteOnly:
        case kOpReadResponseOnly:
            return PacketKind::Only;
        case kOpSendOnlyImm:
        case kOpWriteOnlyImm:
        case kOpReadResponseOnlyImm:
            return PacketKind::OnlyWithImmediate;
        default:
            return PacketKind::Unknown;
    }
}

inline bool opcode_has_immediate(std::uint8_t opcode) noexcept {
    const PacketKind kind = opcode_kind(opcode);
    return kind == PacketKind::LastWithImmediate ||
           kind == PacketKind::OnlyWithImmediate;
}

inline bool opcode_has_reth(std::uint8_t opcode) noexcept {
    return opcode == kOpWriteFirst || opcode == kOpWriteOnly ||
           opcode == kOpWriteOnlyImm || opcode == kOpReadRequest ||
           opcode == kOpAtomicCompareSwap || opcode == kOpAtomicFetchAdd;
}

inline bool opcode_has_atomic_eth(std::uint8_t opcode) noexcept {
    return opcode == kOpAtomicCompareSwap || opcode == kOpAtomicFetchAdd;
}

inline bool opcode_is_data(std::uint8_t opcode) noexcept {
    const MessageFamily family = opcode_family(opcode);
    if (family != MessageFamily::Send && family != MessageFamily::Write &&
        family != MessageFamily::ReadResponse) {
        return false;
    }
    return opcode_kind(opcode) != PacketKind::Unknown;
}

inline bool opcode_consumes_psn(std::uint8_t opcode) noexcept {
    return opcode_family(opcode) != MessageFamily::Acknowledge &&
           opcode_family(opcode) != MessageFamily::Unknown;
}

inline std::uint8_t make_data_opcode(MessageFamily family,
                                     PacketKind kind) noexcept {
    std::uint8_t base = 0;
    switch (family) {
        case MessageFamily::Send:
            base = kOpSendFirst;
            break;
        case MessageFamily::Write:
            base = kOpWriteFirst;
            break;
        case MessageFamily::ReadResponse:
            base = kOpReadResponseFirst;
            break;
        default:
            return 0xFFu;
    }

    std::uint8_t offset = 0;
    switch (kind) {
        case PacketKind::First:
            offset = 0;
            break;
        case PacketKind::Middle:
            offset = 1;
            break;
        case PacketKind::Last:
            offset = 2;
            break;
        case PacketKind::LastWithImmediate:
            offset = 3;
            break;
        case PacketKind::Only:
            offset = 4;
            break;
        case PacketKind::OnlyWithImmediate:
            offset = 5;
            break;
        default:
            return 0xFFu;
    }
    return static_cast<std::uint8_t>(base + offset);
}

// Base Transport Header, 12 bytes, network byte order.
struct Bth {
    std::uint8_t opcode = kOpAcknowledge;
    std::uint16_t pkey = 0xFFFFu;
    std::uint32_t dest_qp = 0;  // 24 bits
    std::uint32_t psn = 0;      // 24 bits
    std::uint8_t pad_count = 0;
    std::uint8_t tver = 0;
    bool solicited = false;
    bool mig_req = false;
    bool ack_req = false;
};

// Address/Atomic Extended Transport Header, 4 bytes.
inline constexpr std::uint8_t kAethAck = 0x00u;
inline constexpr std::uint8_t kAethRnr = 0x20u;
inline constexpr std::uint8_t kAethNak = 0x60u;
inline constexpr std::uint8_t kAethSyndromeMask = 0xE0u;
inline constexpr std::uint8_t kAethValueMask = 0x1Fu;

struct Aeth {
    std::uint8_t syndrome = kAethAck;
    std::uint32_t msn = 0;  // 24 bits

    bool is_ack() const noexcept { return syndrome == kAethAck; }
    bool is_rnr() const noexcept {
        return (syndrome & kAethSyndromeMask) == kAethRnr;
    }
    bool is_nak() const noexcept {
        return (syndrome & kAethSyndromeMask) == kAethNak;
    }
    std::uint8_t value() const noexcept {
        return static_cast<std::uint8_t>(syndrome & kAethValueMask);
    }
    NakCode nak_code() const noexcept {
        return static_cast<NakCode>(value());
    }
    std::uint8_t timer_index() const noexcept { return value(); }
};

inline Aeth make_ack_aeth(std::uint32_t msn) noexcept {
    Aeth aeth;
    aeth.syndrome = kAethAck;
    aeth.msn = psn_normalize(msn);
    return aeth;
}

inline Aeth make_rnr_aeth(std::uint8_t timer_index, std::uint32_t msn) noexcept {
    Aeth aeth;
    aeth.syndrome =
        static_cast<std::uint8_t>(kAethRnr | (timer_index & kAethValueMask));
    aeth.msn = psn_normalize(msn);
    return aeth;
}

inline Aeth make_nak_aeth(NakCode code, std::uint32_t msn) noexcept {
    Aeth aeth;
    aeth.syndrome = static_cast<std::uint8_t>(
        kAethNak | (static_cast<std::uint8_t>(code) & kAethValueMask));
    aeth.msn = psn_normalize(msn);
    return aeth;
}

// RDMA Extended Transport Header, 16 bytes.
struct Reth {
    std::uint64_t virtual_address = 0;
    std::uint32_t rkey = 0;
    std::uint32_t length = 0;
};

inline void encode_bth(const Bth& bth, std::uint8_t* out) noexcept {
    out[0] = bth.opcode;
    std::uint8_t flags = 0;
    if (bth.solicited) {
        flags = static_cast<std::uint8_t>(flags | 0x80u);
    }
    if (bth.mig_req) {
        flags = static_cast<std::uint8_t>(flags | 0x40u);
    }
    flags = static_cast<std::uint8_t>(
        flags | static_cast<std::uint8_t>((bth.pad_count & 0x03u) << 4));
    flags = static_cast<std::uint8_t>(
        flags | static_cast<std::uint8_t>((bth.tver & 0x03u) << 2));
    out[1] = flags;
    detail::store_be16(out + 2, bth.pkey);
    out[4] = 0;
    detail::store_be24(out + 5, bth.dest_qp & 0xFFFFFFu);
    out[8] = bth.ack_req ? 0x80u : 0x00u;
    detail::store_be24(out + 9, bth.psn & 0xFFFFFFu);
}

inline Bth decode_bth(const std::uint8_t* in) noexcept {
    Bth bth;
    bth.opcode = in[0];
    const std::uint8_t flags = in[1];
    bth.solicited = (flags & 0x80u) != 0;
    bth.mig_req = (flags & 0x40u) != 0;
    bth.pad_count =
        static_cast<std::uint8_t>((flags >> 4) & 0x03u);
    bth.tver = static_cast<std::uint8_t>((flags >> 2) & 0x03u);
    bth.pkey = detail::load_be16(in + 2);
    bth.dest_qp = detail::load_be24(in + 5);
    bth.ack_req = (in[8] & 0x80u) != 0;
    bth.psn = detail::load_be24(in + 9);
    return bth;
}

inline void encode_aeth(const Aeth& aeth, std::uint8_t* out) noexcept {
    out[0] = aeth.syndrome;
    detail::store_be24(out + 1, aeth.msn & 0xFFFFFFu);
}

inline Aeth decode_aeth(const std::uint8_t* in) noexcept {
    Aeth aeth;
    aeth.syndrome = in[0];
    aeth.msn = detail::load_be24(in + 1);
    return aeth;
}

inline void encode_reth(const Reth& reth, std::uint8_t* out) noexcept {
    detail::store_be64(out, reth.virtual_address);
    detail::store_be32(out + 8, reth.rkey);
    detail::store_be32(out + 12, reth.length);
}

inline Reth decode_reth(const std::uint8_t* in) noexcept {
    Reth reth;
    reth.virtual_address = detail::load_be64(in);
    reth.rkey = detail::load_be32(in + 8);
    reth.length = detail::load_be32(in + 12);
    return reth;
}

}  // namespace ibrc
