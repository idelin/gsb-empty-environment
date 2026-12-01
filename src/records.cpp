#include "tls13_guard/tls13_guard.hpp"

#include <iterator>
#include <utility>

namespace tls13_guard {

Status parse_record_header(ByteSpan input, RecordHeader& header) {
    if (input.size < 5U) {
        return Status::failure(ErrorCode::TruncatedRecordHeader,
                               "TLS record header requires exactly 5 bytes");
    }

    header.content_type = input[0];
    header.legacy_record_version = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(input[1]) << 8) |
        static_cast<std::uint16_t>(input[2]));
    header.length = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(input[3]) << 8) |
        static_cast<std::uint16_t>(input[4]));
    return Status::success();
}

RecordFramer::RecordFramer(std::uint16_t max_length) : max_length_(max_length) {}

Status RecordFramer::feed(ByteSpan chunk, std::vector<Record>& records) {
    records.clear();

    if (chunk.size != 0U) {
        pending_.insert(pending_.end(), chunk.data, chunk.data + chunk.size);
    }

    while (pending_.size() >= 5U) {
        RecordHeader header;
        const Status header_status =
            parse_record_header(ByteSpan(pending_.data(), 5U), header);
        if (!header_status.ok()) {
            return header_status;
        }

        if (header.length > max_length_) {
            return Status::failure(ErrorCode::RecordLengthTooLarge,
                                   "TLS record length " + std::to_string(header.length) +
                                       " exceeds maximum " + std::to_string(max_length_));
        }

        const std::size_t frame_length = 5U + static_cast<std::size_t>(header.length);
        if (pending_.size() < frame_length) {
            break;
        }

        Record record;
        record.header = header;
        record.payload.assign(pending_.begin() + 5,
                              pending_.begin() + static_cast<std::ptrdiff_t>(frame_length));
        records.push_back(std::move(record));

        pending_.erase(pending_.begin(),
                       pending_.begin() + static_cast<std::ptrdiff_t>(frame_length));
    }

    return Status::success();
}

void RecordFramer::reset() {
    pending_.clear();
}

std::size_t RecordFramer::pending_size() const {
    return pending_.size();
}

Status parse_handshake_header(ByteSpan input, HandshakeHeader& header) {
    if (input.size < 4U) {
        return Status::failure(ErrorCode::TruncatedHandshakeHeader,
                               "handshake header requires exactly 4 bytes");
    }

    header.type = input[0];
    header.length = (static_cast<std::uint32_t>(input[1]) << 16) |
                    (static_cast<std::uint32_t>(input[2]) << 8) |
                    static_cast<std::uint32_t>(input[3]);
    return Status::success();
}

HandshakeReassembler::HandshakeReassembler(std::uint32_t max_message_length)
    : max_message_length_(max_message_length) {}

Status HandshakeReassembler::append(ByteSpan chunk,
                                    ProtectionPhase phase,
                                    std::vector<HandshakeMessage>& messages) {
    messages.clear();

    if (chunk.size != 0U) {
        buffer_.insert(buffer_.end(), chunk.data, chunk.data + chunk.size);
    }

    if (!phase_initialized_) {
        phase_ = phase;
        phase_initialized_ = true;
    } else if (phase != phase_) {
        if (!buffer_.empty()) {
            return Status::failure(
                ErrorCode::CrossPhaseHandshakeFragment,
                "incomplete handshake fragment cannot span plaintext and protected key phases");
        }
        buffer_.clear();
        phase_ = phase;
    }

    while (buffer_.size() >= 4U) {
        HandshakeHeader header;
        const Status header_status =
            parse_handshake_header(ByteSpan(buffer_.data(), 4U), header);
        if (!header_status.ok()) {
            return header_status;
        }

        if (header.length > max_message_length_) {
            return Status::failure(ErrorCode::HandshakeMessageTooLarge,
                                   "handshake message length exceeds configured maximum");
        }

        const std::size_t message_length = 4U + static_cast<std::size_t>(header.length);
        if (buffer_.size() < message_length) {
            break;
        }

        HandshakeMessage message;
        message.type = header.type;
        message.length = header.length;
        message.body.assign(
            buffer_.begin() + 4,
            buffer_.begin() + static_cast<std::ptrdiff_t>(message_length));
        messages.push_back(std::move(message));

        buffer_.erase(buffer_.begin(),
                      buffer_.begin() + static_cast<std::ptrdiff_t>(message_length));
    }

    return Status::success();
}

void HandshakeReassembler::reset() {
    buffer_.clear();
    phase_ = ProtectionPhase::Plaintext;
    phase_initialized_ = false;
}

std::size_t HandshakeReassembler::pending_size() const {
    return buffer_.size();
}

ProtectionPhase HandshakeReassembler::phase() const {
    return phase_;
}

}  // namespace tls13_guard
