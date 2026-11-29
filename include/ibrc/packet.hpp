#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ibrc/bytes.hpp"
#include "ibrc/headers.hpp"
#include "ibrc/psn.hpp"

namespace ibrc {

struct Packet {
    Bth bth;
    bool has_aeth = false;
    Aeth aeth;
    bool has_reth = false;
    Reth reth;
    bool has_atomic = false;
    std::uint64_t atomic_operand_a = 0;
    std::uint64_t atomic_operand_b = 0;
    bool has_imm = false;
    std::uint32_t immediate = 0;
    std::vector<std::uint8_t> payload;
};

inline std::uint8_t padding_for(std::size_t payload_size) noexcept {
    return static_cast<std::uint8_t>((4u - (payload_size % 4u)) % 4u);
}

inline std::size_t packet_header_size(const Packet& packet) noexcept {
    std::size_t size = kBthSize;
    if (packet.has_aeth) {
        size += kAethSize;
    }
    if (packet.has_reth) {
        size += kRethSize;
    }
    if (packet.has_atomic) {
        size += kAtomicEthSize;
    }
    return size;
}

inline std::size_t packet_wire_size(const Packet& packet) noexcept {
    const std::size_t padding =
        static_cast<std::size_t>(packet.bth.pad_count & 0x03u);
    return packet_header_size(packet) + packet.payload.size() +
           (packet.has_imm ? 4u : 0u) + padding;
}

inline std::vector<std::uint8_t> serialize_packet(const Packet& packet) {
    const std::uint8_t padding =
        static_cast<std::uint8_t>(packet.bth.pad_count & 0x03u);
    Bth header = packet.bth;
    header.pad_count = padding;

    const std::size_t total = packet_header_size(packet) + packet.payload.size() +
                              (packet.has_imm ? 4u : 0u) +
                              static_cast<std::size_t>(padding);
    std::vector<std::uint8_t> out(total, 0);

    std::size_t offset = 0;
    encode_bth(header, out.data() + offset);
    offset += kBthSize;
    if (packet.has_aeth) {
        encode_aeth(packet.aeth, out.data() + offset);
        offset += kAethSize;
    }
    if (packet.has_reth) {
        encode_reth(packet.reth, out.data() + offset);
        offset += kRethSize;
    }
    if (packet.has_atomic) {
        detail::store_be64(out.data() + offset, packet.atomic_operand_a);
        detail::store_be64(out.data() + offset + 8, packet.atomic_operand_b);
        offset += kAtomicEthSize;
    }
    if (!packet.payload.empty()) {
        std::copy(packet.payload.begin(), packet.payload.end(),
                  out.begin() + static_cast<std::ptrdiff_t>(offset));
        offset += packet.payload.size();
    }
    if (packet.has_imm) {
        detail::store_be32(out.data() + offset, packet.immediate);
    }
    return out;
}

inline bool parse_packet(const std::uint8_t* data, std::size_t size,
                         Packet* out, std::string* error = nullptr) {
    if (out == nullptr) {
        if (error != nullptr) {
            *error = "null output packet";
        }
        return false;
    }
    if (data == nullptr || size < kBthSize) {
        if (error != nullptr) {
            *error = "packet shorter than BTH";
        }
        return false;
    }

    Packet packet;
    packet.bth = decode_bth(data);
    const MessageFamily family = opcode_family(packet.bth.opcode);
    if (family == MessageFamily::Unknown) {
        if (error != nullptr) {
            *error = "unknown RC opcode";
        }
        return false;
    }

    std::size_t offset = kBthSize;
    if (family == MessageFamily::Acknowledge) {
        if (size != kBthSize + kAethSize) {
            if (error != nullptr) {
                *error = "ACK/NAK must be exactly 16 bytes";
            }
            return false;
        }
        packet.has_aeth = true;
        packet.aeth = decode_aeth(data + offset);
        *out = std::move(packet);
        return true;
    }

    if (opcode_has_reth(packet.bth.opcode)) {
        if (size < offset + kRethSize) {
            if (error != nullptr) {
                *error = "packet shorter than RETH";
            }
            return false;
        }
        packet.has_reth = true;
        packet.reth = decode_reth(data + offset);
        offset += kRethSize;
    }

    if (opcode_has_atomic_eth(packet.bth.opcode)) {
        if (size < offset + kAtomicEthSize) {
            if (error != nullptr) {
                *error = "packet shorter than AtomicETH";
            }
            return false;
        }
        packet.has_atomic = true;
        packet.atomic_operand_a = detail::load_be64(data + offset);
        packet.atomic_operand_b = detail::load_be64(data + offset + 8);
        offset += kAtomicEthSize;
    }

    if (packet.bth.opcode == kOpReadRequest) {
        if (size != offset) {
            if (error != nullptr) {
                *error = "RDMA Read Request has trailing bytes";
            }
            return false;
        }
        *out = std::move(packet);
        return true;
    }

    if (family == MessageFamily::Atomic &&
        packet.bth.opcode != kOpAtomicAck) {
        if (size != offset) {
            if (error != nullptr) {
                *error = "Atomic request has trailing bytes";
            }
            return false;
        }
        *out = std::move(packet);
        return true;
    }

    const std::size_t padding =
        static_cast<std::size_t>(packet.bth.pad_count & 0x03u);
    const bool has_imm = opcode_has_immediate(packet.bth.opcode);
    const std::size_t immediate_size = has_imm ? 4u : 0u;
    if (size < offset + padding + immediate_size) {
        if (error != nullptr) {
            *error = "packet shorter than pad/immediate";
        }
        return false;
    }
    const std::size_t payload_size =
        size - offset - padding - immediate_size;
    packet.payload.assign(data + offset, data + offset + payload_size);
    packet.has_imm = has_imm;
    if (has_imm) {
        packet.immediate =
            detail::load_be32(data + offset + payload_size);
    }
    *out = std::move(packet);
    return true;
}

inline std::optional<Packet> parse_packet(const std::uint8_t* data,
                                          std::size_t size,
                                          std::string* error = nullptr) {
    Packet packet;
    if (!parse_packet(data, size, &packet, error)) {
        return std::nullopt;
    }
    return packet;
}

struct SegmentedMessage {
    MessageFamily family = MessageFamily::Unknown;
    std::uint32_t base_psn = 0;
    std::uint32_t byte_length = 0;
    std::vector<Packet> packets;
};

namespace detail {

inline SegmentedMessage segment_data(MessageFamily family,
                                     const std::vector<std::uint8_t>& data,
                                     std::uint32_t base_psn, std::uint32_t mtu,
                                     std::uint16_t pkey,
                                     std::uint32_t dest_qp,
                                     std::uint64_t remote_address,
                                     std::uint32_t rkey, bool has_imm,
                                     std::uint32_t immediate,
                                     bool request_ack) {
    SegmentedMessage result;
    result.family = family;
    result.base_psn = psn_normalize(base_psn);
    result.byte_length = static_cast<std::uint32_t>(data.size());

    const std::uint32_t chunk = mtu == 0 ? 1u : mtu;
    const std::uint32_t total =
        static_cast<std::uint32_t>(data.size());
    std::uint32_t count = (total + chunk - 1u) / chunk;
    if (count == 0) {
        count = 1;
    }

    for (std::uint32_t index = 0; index < count; ++index) {
        const std::size_t begin =
            static_cast<std::size_t>(index) * static_cast<std::size_t>(chunk);
        const std::size_t end =
            std::min(data.size(), begin + static_cast<std::size_t>(chunk));

        PacketKind kind = PacketKind::Middle;
        if (count == 1) {
            kind = has_imm ? PacketKind::OnlyWithImmediate : PacketKind::Only;
        } else if (index == 0) {
            kind = PacketKind::First;
        } else if (index + 1u == count) {
            kind = has_imm ? PacketKind::LastWithImmediate
                           : PacketKind::Last;
        }

        Packet packet;
        packet.bth.opcode = make_data_opcode(family, kind);
        packet.bth.psn = psn_add(result.base_psn, index);
        packet.bth.pkey = pkey;
        packet.bth.dest_qp = dest_qp & 0xFFFFFFu;
        packet.bth.ack_req = request_ack && (index + 1u == count);
        packet.payload.assign(data.begin() + static_cast<std::ptrdiff_t>(begin),
                             data.begin() + static_cast<std::ptrdiff_t>(end));
        packet.bth.pad_count = padding_for(packet.payload.size());
        packet.has_imm = has_imm && (index + 1u == count);
        if (packet.has_imm) {
            packet.immediate = immediate;
        }

        if (family == MessageFamily::Write &&
            (kind == PacketKind::First || kind == PacketKind::Only ||
             kind == PacketKind::OnlyWithImmediate)) {
            packet.has_reth = true;
            packet.reth.virtual_address = remote_address;
            packet.reth.rkey = rkey;
            packet.reth.length = total;
        }
        result.packets.push_back(std::move(packet));
    }
    return result;
}

}  // namespace detail

inline SegmentedMessage segment_send_or_write(
    MessageOp op, const std::vector<std::uint8_t>& data,
    std::uint32_t base_psn, std::uint32_t mtu, std::uint16_t pkey,
    std::uint32_t dest_qp, std::uint64_t remote_address = 0,
    std::uint32_t rkey = 0, bool has_imm = false, std::uint32_t immediate = 0,
    bool request_ack = true) {
    const MessageFamily family =
        op == MessageOp::Write ? MessageFamily::Write : MessageFamily::Send;
    return detail::segment_data(family, data, base_psn, mtu, pkey, dest_qp,
                                remote_address, rkey, has_imm, immediate,
                                request_ack);
}

inline SegmentedMessage segment_read_request(std::uint64_t remote_address,
                                             std::uint32_t rkey,
                                             std::uint32_t length,
                                             std::uint32_t base_psn,
                                             std::uint16_t pkey,
                                             std::uint32_t dest_qp) {
    SegmentedMessage result;
    result.family = MessageFamily::ReadRequest;
    result.base_psn = psn_normalize(base_psn);
    result.byte_length = length;

    Packet packet;
    packet.bth.opcode = kOpReadRequest;
    packet.bth.psn = result.base_psn;
    packet.bth.pkey = pkey;
    packet.bth.dest_qp = dest_qp & 0xFFFFFFu;
    packet.bth.ack_req = false;
    packet.has_reth = true;
    packet.reth.virtual_address = remote_address;
    packet.reth.rkey = rkey;
    packet.reth.length = length;
    result.packets.push_back(std::move(packet));
    return result;
}

inline SegmentedMessage segment_read_response(
    const std::vector<std::uint8_t>& data, std::uint32_t base_psn,
    std::uint32_t mtu, std::uint16_t pkey, std::uint32_t dest_qp,
    bool request_ack = true) {
    return detail::segment_data(MessageFamily::ReadResponse, data, base_psn,
                                mtu, pkey, dest_qp, 0, 0, false, 0,
                                request_ack);
}

inline Packet make_atomic_request(AtomicOp op, std::uint64_t operand_a,
                                  std::uint64_t operand_b,
                                  std::uint64_t remote_address,
                                  std::uint32_t rkey, std::uint32_t psn,
                                  std::uint16_t pkey,
                                  std::uint32_t dest_qp) {
    Packet packet;
    packet.bth.opcode = op == AtomicOp::FetchAdd ? kOpAtomicFetchAdd
                                                 : kOpAtomicCompareSwap;
    packet.bth.psn = psn_normalize(psn);
    packet.bth.pkey = pkey;
    packet.bth.dest_qp = dest_qp & 0xFFFFFFu;
    packet.bth.ack_req = false;
    packet.has_reth = true;
    packet.reth.virtual_address = remote_address;
    packet.reth.rkey = rkey;
    packet.reth.length = 8;
    packet.has_atomic = true;
    packet.atomic_operand_a = operand_a;
    packet.atomic_operand_b = operand_b;
    return packet;
}

inline Packet make_atomic_ack(std::uint64_t original_value,
                              std::uint32_t psn, std::uint16_t pkey,
                              std::uint32_t dest_qp) {
    Packet packet;
    packet.bth.opcode = kOpAtomicAck;
    packet.bth.psn = psn_normalize(psn);
    packet.bth.pkey = pkey;
    packet.bth.dest_qp = dest_qp & 0xFFFFFFu;
    packet.bth.ack_req = true;
    packet.payload.resize(8);
    detail::store_be64(packet.payload.data(), original_value);
    return packet;
}

inline Packet make_ack_packet(std::uint32_t psn, std::uint32_t msn,
                              std::uint16_t pkey,
                              std::uint32_t dest_qp) {
    Packet packet;
    packet.bth.opcode = kOpAcknowledge;
    packet.bth.psn = psn_normalize(psn);
    packet.bth.pkey = pkey;
    packet.bth.dest_qp = dest_qp & 0xFFFFFFu;
    packet.bth.ack_req = false;
    packet.has_aeth = true;
    packet.aeth = make_ack_aeth(msn);
    return packet;
}

inline Packet make_nak_packet(NakCode code, std::uint32_t psn,
                              std::uint32_t msn, std::uint16_t pkey,
                              std::uint32_t dest_qp) {
    Packet packet;
    packet.bth.opcode = kOpAcknowledge;
    packet.bth.psn = psn_normalize(psn);
    packet.bth.pkey = pkey;
    packet.bth.dest_qp = dest_qp & 0xFFFFFFu;
    packet.bth.ack_req = false;
    packet.has_aeth = true;
    packet.aeth = make_nak_aeth(code, msn);
    return packet;
}

inline Packet make_rnr_packet(std::uint8_t timer_index, std::uint32_t psn,
                              std::uint32_t msn, std::uint16_t pkey,
                              std::uint32_t dest_qp) {
    Packet packet;
    packet.bth.opcode = kOpAcknowledge;
    packet.bth.psn = psn_normalize(psn);
    packet.bth.pkey = pkey;
    packet.bth.dest_qp = dest_qp & 0xFFFFFFu;
    packet.bth.ack_req = false;
    packet.has_aeth = true;
    packet.aeth = make_rnr_aeth(timer_index, msn);
    return packet;
}

enum class ReassemblyStatus : std::uint8_t {
    FirstAccepted,
    MiddleAccepted,
    Completed,
    UnexpectedPacket,
    LengthMismatch,
    TooLarge,
};

class MessageReassembler {
public:
    explicit MessageReassembler(std::size_t max_message_bytes = 1u << 20)
        : max_message_bytes_(max_message_bytes) {}

    void reset() noexcept {
        active_ = false;
        family_ = MessageFamily::Unknown;
        start_psn_ = 0;
        has_reth_ = false;
        reth_ = Reth{};
        data_.clear();
    }

    bool active() const noexcept { return active_; }
    MessageFamily family() const noexcept { return family_; }
    std::uint32_t start_psn() const noexcept { return start_psn_; }
    bool has_reth() const noexcept { return has_reth_; }
    const Reth& reth() const noexcept { return reth_; }
    const std::vector<std::uint8_t>& data() const noexcept { return data_; }
    std::vector<std::uint8_t>& data() noexcept { return data_; }

    ReassemblyStatus accept(const Packet& packet) {
        const MessageFamily family = opcode_family(packet.bth.opcode);
        if (family != MessageFamily::Send && family != MessageFamily::Write &&
            family != MessageFamily::ReadResponse) {
            return ReassemblyStatus::UnexpectedPacket;
        }
        const PacketKind kind = opcode_kind(packet.bth.opcode);
        if (kind == PacketKind::Unknown) {
            return ReassemblyStatus::UnexpectedPacket;
        }

        if (!active_) {
            if (kind == PacketKind::First) {
                if (packet.payload.size() > max_message_bytes_) {
                    return ReassemblyStatus::TooLarge;
                }
                if (family == MessageFamily::Write && packet.has_reth &&
                    static_cast<std::size_t>(packet.reth.length) >
                        max_message_bytes_) {
                    return ReassemblyStatus::TooLarge;
                }
                if (!begin(packet, family)) {
                    return ReassemblyStatus::UnexpectedPacket;
                }
                return ReassemblyStatus::FirstAccepted;
            }
            if (kind == PacketKind::Only ||
                kind == PacketKind::OnlyWithImmediate) {
                if (packet.payload.size() > max_message_bytes_) {
                    return ReassemblyStatus::TooLarge;
                }
                if (family == MessageFamily::Write && packet.has_reth &&
                    static_cast<std::size_t>(packet.reth.length) >
                        max_message_bytes_) {
                    return ReassemblyStatus::TooLarge;
                }
                if (!begin(packet, family)) {
                    return ReassemblyStatus::UnexpectedPacket;
                }
                return finish();
            }
            return ReassemblyStatus::UnexpectedPacket;
        }

        if (family != family_) {
            return ReassemblyStatus::UnexpectedPacket;
        }
        if (kind == PacketKind::Middle) {
            if (!append(packet.payload)) {
                return ReassemblyStatus::TooLarge;
            }
            return ReassemblyStatus::MiddleAccepted;
        }
        if (kind == PacketKind::Last ||
            kind == PacketKind::LastWithImmediate) {
            if (!append(packet.payload)) {
                return ReassemblyStatus::TooLarge;
            }
            return finish();
        }
        return ReassemblyStatus::UnexpectedPacket;
    }

private:
    bool begin(const Packet& packet, MessageFamily family) {
        if (family == MessageFamily::Write) {
            if (!packet.has_reth) {
                return false;
            }
            reth_ = packet.reth;
            has_reth_ = true;
        } else {
            has_reth_ = false;
            reth_ = Reth{};
        }
        family_ = family;
        start_psn_ = packet.bth.psn;
        data_.clear();
        if (!append(packet.payload)) {
            return false;
        }
        active_ = true;
        return true;
    }

    bool append(const std::vector<std::uint8_t>& bytes) {
        if (bytes.size() > max_message_bytes_ - data_.size()) {
            return false;
        }
        data_.insert(data_.end(), bytes.begin(), bytes.end());
        return true;
    }

    ReassemblyStatus finish() {
        active_ = false;
        if (family_ == MessageFamily::Write && has_reth_ &&
            data_.size() != static_cast<std::size_t>(reth_.length)) {
            return ReassemblyStatus::LengthMismatch;
        }
        return ReassemblyStatus::Completed;
    }

    std::size_t max_message_bytes_ = 1u << 20;
    bool active_ = false;
    MessageFamily family_ = MessageFamily::Unknown;
    std::uint32_t start_psn_ = 0;
    bool has_reth_ = false;
    Reth reth_;
    std::vector<std::uint8_t> data_;
};

}  // namespace ibrc
