#include "zrtp/wire.hpp"

#include <cstring>

namespace zrtp {

namespace {

constexpr std::uint32_t kCrc32cReflectedPolynomial = 0x82F63B78u;

std::uint32_t update_crc32c(std::uint32_t crc, ByteView bytes) noexcept {
    for (const std::uint8_t byte : bytes) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^
                  (kCrc32cReflectedPolynomial & (0u - (crc & 1u)));
        }
    }
    return crc;
}

}  // namespace

const char* message_type_name(MessageType type) noexcept {
    switch (type) {
        case MessageType::Hello:
            return "Hello";
        case MessageType::Commit:
            return "Commit";
        case MessageType::DhPart1:
            return "DHPart1";
        case MessageType::DhPart2:
            return "DHPart2";
        case MessageType::Confirm1:
            return "Confirm1";
        case MessageType::Confirm2:
            return "Confirm2";
        case MessageType::Unknown:
        default:
            return "Unknown";
    }
}

std::string message_type_block(MessageType type) {
    switch (type) {
        case MessageType::Hello:
            return "Hello   ";
        case MessageType::Commit:
            return "Commit  ";
        case MessageType::DhPart1:
            return "DHPart1 ";
        case MessageType::DhPart2:
            return "DHPart2 ";
        case MessageType::Confirm1:
            return "Confirm1";
        case MessageType::Confirm2:
            return "Confirm2";
        case MessageType::Unknown:
        default:
            return "Unknown ";
    }
}

MessageType message_type_from_block(ByteView block) noexcept {
    if (block.size() != 8) {
        return MessageType::Unknown;
    }
    const char* bytes = reinterpret_cast<const char*>(block.data());
    if (std::memcmp(bytes, "Hello   ", 8) == 0) return MessageType::Hello;
    if (std::memcmp(bytes, "Commit  ", 8) == 0) return MessageType::Commit;
    if (std::memcmp(bytes, "DHPart1 ", 8) == 0) return MessageType::DhPart1;
    if (std::memcmp(bytes, "DHPart2 ", 8) == 0) return MessageType::DhPart2;
    if (std::memcmp(bytes, "Confirm1", 8) == 0) return MessageType::Confirm1;
    if (std::memcmp(bytes, "Confirm2", 8) == 0) return MessageType::Confirm2;
    return MessageType::Unknown;
}

std::uint32_t crc32c(ByteView bytes) noexcept {
    std::uint32_t crc = 0xFFFFFFFFu;
    crc = update_crc32c(crc, bytes);
    return crc ^ 0xFFFFFFFFu;
}

bool crc32c_check(ByteView packet) noexcept {
    if (packet.size() < kCrcSize) {
        return false;
    }
    const std::uint32_t stored =
        read_be32(packet, packet.size() - kCrcSize);
    return stored == crc32c(packet.first(packet.size() - kCrcSize));
}

void append_crc32c(Bytes& packet) {
    const std::uint32_t crc = crc32c(packet);
    append_be32(packet, crc);
}

Result<Packet> parse_packet(ByteView datagram) {
    if (datagram.size() < kMinimumPacketSize) {
        return Result<Packet>::failure(ErrorCode::Truncated,
                                       "ZRTP packet is shorter than the fixed headers and CRC",
                                       datagram.size());
    }
    if ((datagram.size() & 3u) != 0) {
        return Result<Packet>::failure(ErrorCode::Misaligned,
                                       "ZRTP packet byte length is not 4-byte aligned", 0);
    }

    const std::uint16_t prefix = read_be16(datagram, 0);
    if (prefix != kZrtpPrefix) {
        return Result<Packet>::failure(ErrorCode::BadZrtpPrefix,
                                       "invalid 0x1000 ZRTP prefix", 0);
    }
    const std::uint32_t magic = read_be32(datagram, 4);
    if (magic != kZrtpMagicCookie) {
        return Result<Packet>::failure(ErrorCode::BadMagicCookie,
                                       "invalid ZRTP magic cookie", 4);
    }
    const std::uint16_t message_prefix = read_be16(datagram, 12);
    if (message_prefix != kZrtpMessagePrefix) {
        return Result<Packet>::failure(ErrorCode::BadMessagePrefix,
                                       "invalid 0x505A ZRTP message prefix", 12);
    }

    const std::uint16_t length_words = read_be16(datagram, 14);
    if (length_words < 3) {
        return Result<Packet>::failure(
            ErrorCode::BadLength,
            "message Length must include the 3-word message header", 14);
    }
    const std::uint64_t expected_size =
        static_cast<std::uint64_t>(kZrtpHeaderSize) +
        static_cast<std::uint64_t>(length_words) * 4u + kCrcSize;
    if (expected_size != datagram.size()) {
        return Result<Packet>::failure(
            ErrorCode::LengthMismatch,
            "Length is not the RFC 6189 message word count (ZRTP header and CRC excluded)",
            14);
    }

    const std::uint32_t stored_crc =
        read_be32(datagram, datagram.size() - kCrcSize);
    const std::uint32_t calculated_crc =
        crc32c(datagram.first(datagram.size() - kCrcSize));
    if (stored_crc != calculated_crc) {
        return Result<Packet>::failure(ErrorCode::CrcMismatch,
                                       "CRC-32C does not cover the packet prefix",
                                       datagram.size() - kCrcSize);
    }

    const std::string type_block(
        reinterpret_cast<const char*>(datagram.data() + 16), 8);
    const MessageType type = message_type_from_block(datagram.subview(16, 8));
    if (type == MessageType::Unknown) {
        return Result<Packet>::failure(ErrorCode::UnsupportedMessageType,
                                       "unrecognized 8-byte ZRTP message type", 16);
    }

    Packet result;
    result.sequence = read_be16(datagram, 2);
    result.ssrc = read_be32(datagram, 8);
    result.length_words = length_words;
    result.type = type;
    result.type_block = type_block;
    result.crc = stored_crc;
    result.raw.assign(datagram.begin(), datagram.end());
    const std::size_t message_size =
        static_cast<std::size_t>(length_words) * 4u;
    result.message.assign(datagram.begin() + kZrtpHeaderSize,
                          datagram.begin() + kZrtpHeaderSize + message_size);
    result.payload.assign(datagram.begin() + kZrtpHeaderSize + kMessageHeaderSize,
                          datagram.begin() + kZrtpHeaderSize + message_size);
    return Result<Packet>::success(std::move(result));
}

Result<Bytes> build_packet(std::uint16_t sequence, std::uint32_t ssrc,
                           MessageType type, ByteView payload) {
    if (type == MessageType::Unknown) {
        return Result<Bytes>::failure(ErrorCode::UnsupportedMessageType,
                                      "cannot serialize an unknown ZRTP message type");
    }
    if ((payload.size() & 3u) != 0) {
        return Result<Bytes>::failure(
            ErrorCode::Misaligned,
            "variable-length message payload must be a multiple of four bytes");
    }
    const std::uint32_t length_words =
        3u + static_cast<std::uint32_t>(payload.size() / 4u);
    if (length_words > 0xFFFFu) {
        return Result<Bytes>::failure(ErrorCode::BadLength,
                                      "message is too large for the 16-bit Length field");
    }

    Bytes packet;
    packet.reserve(kZrtpHeaderSize + length_words * 4u + kCrcSize);
    append_be16(packet, kZrtpPrefix);
    append_be16(packet, sequence);
    append_be32(packet, kZrtpMagicCookie);
    append_be32(packet, ssrc);
    append_be16(packet, kZrtpMessagePrefix);
    append_be16(packet, static_cast<std::uint16_t>(length_words));
    const std::string block = message_type_block(type);
    packet.insert(packet.end(), block.begin(), block.end());
    append_bytes(packet, payload);
    append_crc32c(packet);
    return Result<Bytes>::success(std::move(packet));
}

Result<Bytes> repair_crc(ByteView packet) {
    if (packet.size() < kMinimumPacketSize || (packet.size() & 3u) != 0) {
        return Result<Bytes>::failure(ErrorCode::MalformedMessage,
                                      "cannot repair CRC of a malformed packet");
    }
    Bytes result(packet.begin(), packet.end());
    const std::uint32_t crc = crc32c(ByteView(result.data(), result.size() - kCrcSize));
    for (std::size_t i = 0; i < kCrcSize; ++i) {
        result[result.size() - kCrcSize + i] =
            static_cast<std::uint8_t>(crc >> (24 - 8 * i));
    }
    return Result<Bytes>::success(std::move(result));
}

}  // namespace zrtp
