#include "teap/reassembly.hpp"

#include <algorithm>
#include <stdexcept>

namespace teap {

FragmentAssembler::FragmentAssembler(ReassemblyConfig config) : config_(std::move(config)) {}

void FragmentAssembler::reset() noexcept {
    active_ = false;
    declared_length_ = 0;
    buffer_.clear();
}

Status FragmentAssembler::feed(const TeapPacket& packet, Bytes& complete_message) {
    complete_message.clear();
    const TeapHeader& header = packet.teap;

    if (header.length_included) {
        if (active_) {
            return Status::failure(ErrorCode::FragmentOrder,
                                   "length-bearing first fragment arrived while reassembly is active");
        }
        if (!header.more_fragments) {
            return Status::failure(ErrorCode::UnexpectedLengthBit,
                                   "L bit is set without M bit");
        }
        if (header.message_length > config_.max_message_bytes) {
            return Status::failure(ErrorCode::LengthOverflow,
                                   "declared reassembled length exceeds maximum");
        }
        if (packet.payload.size() > header.message_length) {
            return Status::failure(ErrorCode::LengthOverflow,
                                   "first fragment exceeds declared message length");
        }

        active_ = true;
        declared_length_ = header.message_length;
        buffer_.assign(packet.payload.data(),
                       packet.payload.data() + packet.payload.size());
        return Status::success();
    }

    if (header.more_fragments) {
        if (!active_) {
            return Status::failure(ErrorCode::FragmentOrder,
                                   "continuation fragment arrived without a length-bearing first fragment");
        }
        if (buffer_.size() + packet.payload.size() > declared_length_ ||
            buffer_.size() + packet.payload.size() > config_.max_message_bytes) {
            return Status::failure(ErrorCode::LengthOverflow,
                                   "reassembled fragment data exceeds declared/maximum length");
        }
        buffer_.insert(buffer_.end(), packet.payload.data(),
                       packet.payload.data() + packet.payload.size());
        return Status::success();
    }

    if (active_) {
        const std::size_t final_size = buffer_.size() + packet.payload.size();
        if (final_size != declared_length_) {
            return Status::failure(ErrorCode::LengthMismatch,
                                   "final fragment size does not match Message Length");
        }
        buffer_.insert(buffer_.end(), packet.payload.data(),
                       packet.payload.data() + packet.payload.size());
        complete_message = std::move(buffer_);
        reset();
        return Status::success();
    }

    complete_message.assign(packet.payload.data(),
                           packet.payload.data() + packet.payload.size());
    return Status::success();
}

Status FragmentAssembler::feed_wire(ByteView wire, Bytes& complete_message,
                                    TeapPacket* parsed_packet) {
    TeapPacket packet;
    Status status = parse_teap_packet(wire, packet, config_.packet_options);
    if (!status.ok()) {
        return status;
    }
    if (parsed_packet != nullptr) {
        *parsed_packet = packet;
    }
    return feed(packet, complete_message);
}

std::vector<Bytes> fragment_teap_message(ByteView message,
                                        std::size_t max_payload_per_packet,
                                        std::uint8_t identifier,
                                        std::uint8_t code) {
    if (max_payload_per_packet == 0) {
        throw std::invalid_argument("fragment payload limit must be nonzero");
    }

    std::vector<Bytes> packets;
    if (message.size() <= max_payload_per_packet) {
        packets.push_back(build_teap_packet(code, identifier, message, 0, 0));
        return packets;
    }

    std::size_t offset = 0;
    bool first = true;
    while (offset < message.size()) {
        const std::size_t chunk_size = std::min(max_payload_per_packet, message.size() - offset);
        ByteView chunk = message.subview(offset, chunk_size);
        const bool last = offset + chunk_size == message.size();
        std::uint8_t flags = 0;
        std::uint32_t declared_length = 0;
        if (first) {
            flags = TEAP_FLAG_LENGTH_INCLUDED | TEAP_FLAG_MORE_FRAGMENTS;
            declared_length = static_cast<std::uint32_t>(message.size());
            first = false;
        } else if (!last) {
            flags = TEAP_FLAG_MORE_FRAGMENTS;
        }
        packets.push_back(build_teap_packet(code, identifier, chunk, flags, declared_length));
        offset += chunk_size;
    }
    return packets;
}

Status reassemble_packets(const std::vector<Bytes>& packets, Bytes& message,
                          const ReassemblyConfig& config) {
    FragmentAssembler assembler(config);
    for (const Bytes& packet : packets) {
        Bytes complete;
        Status status = assembler.feed_wire(packet, complete);
        if (!status.ok()) {
            return status;
        }
        if (!complete.empty() || !assembler.is_assembling()) {
            message = std::move(complete);
        }
    }
    if (assembler.is_assembling()) {
        return Status::failure(ErrorCode::Truncated, "fragment sequence ended before final fragment");
    }
    return Status::success();
}

} // namespace teap
