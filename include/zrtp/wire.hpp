#ifndef ZRTP_WIRE_HPP
#define ZRTP_WIRE_HPP

#include <cstdint>
#include <string>

#include "bytes.hpp"
#include "error.hpp"

namespace zrtp {

constexpr std::uint16_t kZrtpPrefix = 0x1000;
constexpr std::uint16_t kZrtpMessagePrefix = 0x505A;
constexpr std::uint32_t kZrtpMagicCookie = 0x5A525450u;
constexpr std::size_t kZrtpHeaderSize = 12;
constexpr std::size_t kMessageHeaderSize = 12;
constexpr std::size_t kCrcSize = 4;
constexpr std::size_t kMinimumPacketSize =
    kZrtpHeaderSize + kMessageHeaderSize + kCrcSize;

enum class MessageType {
    Hello,
    Commit,
    DhPart1,
    DhPart2,
    Confirm1,
    Confirm2,
    Unknown
};

const char* message_type_name(MessageType type) noexcept;
std::string message_type_block(MessageType type);
MessageType message_type_from_block(ByteView block) noexcept;

std::uint32_t crc32c(ByteView bytes) noexcept;
bool crc32c_check(ByteView packet) noexcept;
void append_crc32c(Bytes& packet);

struct Packet {
    std::uint16_t sequence = 0;
    std::uint32_t ssrc = 0;
    std::uint16_t length_words = 0;
    MessageType type = MessageType::Unknown;
    std::string type_block;
    std::uint32_t crc = 0;

    // Full datagram, including the ZRTP header and final CRC.
    Bytes raw;
    // Message bytes beginning with 0x505A and ending immediately before CRC.
    // RFC 6189 hashes and authenticates this representation, not raw.
    Bytes message;
    // Message type block's following bytes (that is, bytes after the 12-byte
    // ZRTP message header).
    Bytes payload;
};

Result<Packet> parse_packet(ByteView datagram);

// Builds a complete ZRTP packet. payload is everything after the eight-byte
// ASCII message type and must be a multiple of four bytes. The generated
// Length counts only message words (excluding the 12-byte ZRTP header and the
// terminating CRC), as required by RFC 6189.
Result<Bytes> build_packet(std::uint16_t sequence, std::uint32_t ssrc,
                           MessageType type, ByteView payload);

// Recomputes and replaces the final CRC without changing other bytes.
Result<Bytes> repair_crc(ByteView packet);

}  // namespace zrtp

#endif  // ZRTP_WIRE_HPP
