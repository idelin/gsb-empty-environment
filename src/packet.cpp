#include "pgp/packet.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>

namespace pgp {
namespace {

class Reader {
public:
    explicit Reader(ByteView input) : input_(input) {}

    [[nodiscard]] bool empty() const noexcept { return position_ >= input_.size; }
    [[nodiscard]] std::size_t position() const noexcept { return position_; }
    [[nodiscard]] std::size_t remaining() const noexcept {
        return input_.size - position_;
    }

    bool read_u8(std::uint8_t& value) noexcept {
        if (remaining() < 1U) {
            return false;
        }
        value = input_.data[position_];
        ++position_;
        return true;
    }

    bool read_u16(std::uint16_t& value) noexcept {
        if (remaining() < 2U) {
            return false;
        }
        value = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(input_.data[position_]) << 8U) |
            static_cast<std::uint16_t>(input_.data[position_ + 1U]));
        position_ += 2U;
        return true;
    }

    bool read_u32(std::uint32_t& value) noexcept {
        if (remaining() < 4U) {
            return false;
        }
        value = (static_cast<std::uint32_t>(input_.data[position_]) << 24U) |
                (static_cast<std::uint32_t>(input_.data[position_ + 1U]) << 16U) |
                (static_cast<std::uint32_t>(input_.data[position_ + 2U]) << 8U) |
                static_cast<std::uint32_t>(input_.data[position_ + 3U]);
        position_ += 4U;
        return true;
    }

    [[nodiscard]] const std::uint8_t* current() const noexcept {
        return input_.data + position_;
    }

    void skip(std::size_t count) noexcept { position_ += count; }

private:
    ByteView input_;
    std::size_t position_ = 0;
};

bool account_body(std::uint64_t length, std::uint64_t& stream_total,
                  const PacketLimits& limits, std::size_t offset, Error& error) {
    if (length > limits.max_packet_body_size) {
        error = make_error(ErrorCode::BodyTooLarge, offset,
                           "packet body exceeds configured maximum");
        return false;
    }
    if (stream_total > limits.max_stream_body_size ||
        length > limits.max_stream_body_size - stream_total) {
        error = make_error(ErrorCode::BodyTooLarge, offset,
                           "stream body budget exceeded");
        return false;
    }
    stream_total += length;
    return true;
}

bool read_new_length(Reader& reader, std::uint64_t& length, bool& partial,
                     std::size_t offset, Error& error) {
    std::uint8_t first = 0;
    if (!reader.read_u8(first)) {
        error = make_error(ErrorCode::Truncated, offset,
                           "missing new-format length octet");
        return false;
    }

    if (first < 192U) {
        length = first;
        partial = false;
        return true;
    }
    if (first < 224U) {
        std::uint8_t second = 0;
        if (!reader.read_u8(second)) {
            error = make_error(ErrorCode::Truncated, offset,
                               "truncated two-octet packet length");
            return false;
        }
        length = (static_cast<std::uint64_t>(first - 192U) << 8U) +
                 static_cast<std::uint64_t>(second) + 192U;
        partial = false;
        return true;
    }
    if (first < 255U) {
        const unsigned int exponent = static_cast<unsigned int>(first & 0x1FU);
        length = std::uint64_t{1} << exponent;
        partial = true;
        return true;
    }

    std::uint32_t value = 0;
    if (!reader.read_u32(value)) {
        error = make_error(ErrorCode::Truncated, offset,
                           "truncated five-octet packet length");
        return false;
    }
    length = value;
    partial = false;
    return true;
}

}  // namespace

const char* to_string(PacketTag tag) noexcept {
    switch (tag) {
        case PacketTag::Reserved:
            return "Reserved";
        case PacketTag::PublicKeyEncryptedSessionKey:
            return "Public-Key Encrypted Session Key";
        case PacketTag::Signature:
            return "Signature";
        case PacketTag::SymmetricKeyEncryptedSessionKey:
            return "Symmetric-Key Encrypted Session Key";
        case PacketTag::OnePassSignature:
            return "One-Pass Signature";
        case PacketTag::SecretKey:
            return "Secret Key";
        case PacketTag::PublicKey:
            return "Public Key";
        case PacketTag::SecretSubkey:
            return "Secret Subkey";
        case PacketTag::CompressedData:
            return "Compressed Data";
        case PacketTag::SymmetricallyEncryptedData:
            return "Symmetrically Encrypted Data";
        case PacketTag::Marker:
            return "Marker";
        case PacketTag::LiteralData:
            return "Literal Data";
        case PacketTag::Trust:
            return "Trust";
        case PacketTag::UserId:
            return "User ID";
        case PacketTag::PublicSubkey:
            return "Public Subkey";
        case PacketTag::UserAttribute:
            return "User Attribute";
        case PacketTag::SymmetricallyEncryptedIntegrityProtectedData:
            return "Symmetrically Encrypted Integrity Protected Data";
        case PacketTag::ModificationDetectionCode:
            return "Modification Detection Code";
        case PacketTag::AeadEncryptedData:
            return "AEAD Encrypted Data";
    }
    return "Unknown";
}

bool is_encrypted_packet(PacketTag tag) noexcept {
    return tag == PacketTag::SymmetricallyEncryptedData ||
           tag == PacketTag::SymmetricallyEncryptedIntegrityProtectedData ||
           tag == PacketTag::AeadEncryptedData;
}

bool is_partial_body_allowed(PacketTag tag) noexcept {
    return tag == PacketTag::LiteralData || tag == PacketTag::CompressedData ||
           is_encrypted_packet(tag);
}

PacketStreamResult parse_packet_stream(ByteView input,
                                       const PacketLimits& limits) {
    PacketStreamResult result;
    Reader reader(input);
    std::uint64_t stream_total = 0;

    while (!reader.empty()) {
        if (result.packets.size() >= static_cast<std::size_t>(limits.max_packets)) {
            result.error = make_error(ErrorCode::TooManyPackets, reader.position(),
                                      "packet count exceeds configured maximum");
            return result;
        }

        const std::size_t packet_start = reader.position();
        std::uint8_t first = 0;
        if (!reader.read_u8(first)) {
            result.error = make_error(ErrorCode::Truncated, packet_start,
                                      "missing packet tag octet");
            return result;
        }
        if ((first & 0x80U) == 0U) {
            result.error = make_error(ErrorCode::InvalidPacketHeader, packet_start,
                                      "packet tag bit 7 is not set");
            return result;
        }

        Packet packet;
        packet.stream_offset = packet_start;
        packet.old_format = (first & 0x40U) == 0U;

        if (packet.old_format) {
            const std::uint8_t tag_number =
                static_cast<std::uint8_t>((first >> 2U) & 0x0FU);
            if (tag_number == 0U) {
                result.error = make_error(ErrorCode::InvalidPacketTag, packet_start,
                                          "reserved old-format packet tag 0");
                return result;
            }
            packet.raw_tag = tag_number;
            packet.tag = static_cast<PacketTag>(tag_number);
            const std::uint8_t length_type = static_cast<std::uint8_t>(first & 0x03U);

            std::uint64_t length = 0;
            if (length_type == 0U) {
                std::uint8_t value = 0;
                if (!reader.read_u8(value)) {
                    result.error = make_error(ErrorCode::Truncated, packet_start,
                                              "truncated old-format length");
                    return result;
                }
                length = value;
            } else if (length_type == 1U) {
                std::uint16_t value = 0;
                if (!reader.read_u16(value)) {
                    result.error = make_error(ErrorCode::Truncated, packet_start,
                                              "truncated old-format two-octet length");
                    return result;
                }
                length = value;
            } else if (length_type == 2U) {
                std::uint32_t value = 0;
                if (!reader.read_u32(value)) {
                    result.error = make_error(ErrorCode::Truncated, packet_start,
                                              "truncated old-format four-octet length");
                    return result;
                }
                length = value;
            } else {
                if (!is_partial_body_allowed(packet.tag)) {
                    result.error = make_error(
                        ErrorCode::PartialBodyNotAllowed, packet_start,
                        "indeterminate length is only legal for literal, compressed, "
                        "or encrypted packets");
                    return result;
                }
                packet.indeterminate_length = true;
                packet.segment_count = 1;
                length = static_cast<std::uint64_t>(reader.remaining());
                if (!account_body(length, stream_total, limits, packet_start,
                                  result.error)) {
                    return result;
                }
                packet.body.assign(reader.current(), reader.current() + reader.remaining());
                packet.declared_body_size = length;
                reader.skip(reader.remaining());
                packet.header_size = reader.position() - packet_start - packet.body.size();
                result.packets.push_back(std::move(packet));
                continue;
            }

            packet.segment_count = 1;
            if (!account_body(length, stream_total, limits, packet_start,
                              result.error)) {
                return result;
            }
            if (length > static_cast<std::uint64_t>(reader.remaining()) ||
                length > static_cast<std::uint64_t>(
                             std::numeric_limits<std::size_t>::max())) {
                result.error = make_error(
                    ErrorCode::Truncated, packet_start,
                    "old-format packet body is truncated");
                return result;
            }
            const std::size_t body_size = static_cast<std::size_t>(length);
            packet.body.assign(reader.current(),
                               reader.current() + body_size);
            packet.declared_body_size = length;
            reader.skip(body_size);
            packet.header_size = reader.position() - packet_start - packet.body.size();
            result.packets.push_back(std::move(packet));
            continue;
        }

        const std::uint8_t tag_number = static_cast<std::uint8_t>(first & 0x3FU);
        if (tag_number == 0U) {
            result.error = make_error(ErrorCode::InvalidPacketTag, packet_start,
                                      "reserved new-format packet tag 0");
            return result;
        }
        packet.raw_tag = tag_number;
        packet.tag = static_cast<PacketTag>(tag_number);

        std::uint64_t length = 0;
        bool partial = false;
        if (!read_new_length(reader, length, partial, packet_start, result.error)) {
            return result;
        }

        if (!partial) {
            packet.segment_count = 1;
            if (!account_body(length, stream_total, limits, packet_start,
                              result.error)) {
                return result;
            }
            if (length > static_cast<std::uint64_t>(reader.remaining()) ||
                length > static_cast<std::uint64_t>(
                             std::numeric_limits<std::size_t>::max())) {
                result.error = make_error(ErrorCode::Truncated, packet_start,
                                          "new-format packet body is truncated");
                return result;
            }
            const std::size_t body_size = static_cast<std::size_t>(length);
            packet.body.assign(reader.current(), reader.current() + body_size);
            packet.declared_body_size = length;
            reader.skip(body_size);
            packet.header_size = reader.position() - packet_start - packet.body.size();
            result.packets.push_back(std::move(packet));
            continue;
        }

        if (!is_partial_body_allowed(packet.tag)) {
            result.error = make_error(
                ErrorCode::PartialBodyNotAllowed, packet_start,
                "partial body length is only legal for literal, compressed, "
                "or encrypted packets");
            return result;
        }
        packet.partial_length = true;

        std::uint32_t segments = 0;
        std::uint64_t total = 0;
        bool finished = false;
        while (!finished) {
            if (segments >= limits.max_partial_segments) {
                result.error = make_error(
                    ErrorCode::TooManyPartialSegments, packet_start,
                    "partial body segment count exceeds configured maximum");
                return result;
            }
            if (total > limits.max_packet_body_size ||
                length > limits.max_packet_body_size - total) {
                result.error = make_error(ErrorCode::BodyTooLarge, packet_start,
                                          "partial body exceeds packet body limit");
                return result;
            }
            if (stream_total > limits.max_stream_body_size ||
                length > limits.max_stream_body_size - stream_total) {
                result.error = make_error(ErrorCode::BodyTooLarge, packet_start,
                                          "partial body exceeds stream body budget");
                return result;
            }
            if (length > static_cast<std::uint64_t>(reader.remaining())) {
                result.error = make_error(ErrorCode::Truncated, packet_start,
                                          "partial body chunk is truncated");
                return result;
            }
            if (length > static_cast<std::uint64_t>(
                             std::numeric_limits<std::size_t>::max()) ||
                length > static_cast<std::uint64_t>(
                             std::numeric_limits<std::size_t>::max() -
                             packet.body.size())) {
                result.error = make_error(ErrorCode::LengthOverflow, packet_start,
                                          "partial body size overflow");
                return result;
            }

            const std::size_t chunk_size = static_cast<std::size_t>(length);
            const std::size_t old_size = packet.body.size();
            packet.body.resize(old_size + chunk_size);
            std::copy(reader.current(), reader.current() + chunk_size,
                      packet.body.begin() + static_cast<std::ptrdiff_t>(old_size));
            reader.skip(chunk_size);
            total += length;
            stream_total += length;
            ++segments;

            bool next_partial = false;
            if (!read_new_length(reader, length, next_partial, packet_start,
                                 result.error)) {
                return result;
            }
            if (!next_partial) {
                finished = true;
            }
        }

        if (segments >= limits.max_partial_segments) {
            result.error = make_error(
                ErrorCode::TooManyPartialSegments, packet_start,
                "partial body segment count exceeds configured maximum");
            return result;
        }
        if (total > limits.max_packet_body_size ||
            length > limits.max_packet_body_size - total) {
            result.error = make_error(ErrorCode::BodyTooLarge, packet_start,
                                      "partial body exceeds packet body limit");
            return result;
        }
        if (stream_total > limits.max_stream_body_size ||
            length > limits.max_stream_body_size - stream_total) {
            result.error = make_error(ErrorCode::BodyTooLarge, packet_start,
                                      "partial body exceeds stream body budget");
            return result;
        }
        if (length > static_cast<std::uint64_t>(reader.remaining())) {
            result.error = make_error(ErrorCode::Truncated, packet_start,
                                      "final partial body chunk is truncated");
            return result;
        }
        if (length > static_cast<std::uint64_t>(
                         std::numeric_limits<std::size_t>::max()) ||
            length > static_cast<std::uint64_t>(
                         std::numeric_limits<std::size_t>::max() -
                         packet.body.size())) {
            result.error = make_error(ErrorCode::LengthOverflow, packet_start,
                                      "final partial body size overflow");
            return result;
        }

        const std::size_t final_size = static_cast<std::size_t>(length);
        const std::size_t final_old_size = packet.body.size();
        packet.body.resize(final_old_size + final_size);
        std::copy(reader.current(), reader.current() + final_size,
                  packet.body.begin() + static_cast<std::ptrdiff_t>(final_old_size));
        reader.skip(final_size);
        total += length;
        stream_total += length;
        ++segments;

        packet.segment_count = segments;
        packet.declared_body_size = total;
        packet.header_size = reader.position() - packet_start - packet.body.size();
        result.packets.push_back(std::move(packet));
    }

    return result;
}

}  // namespace pgp
