#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "s2/ccm.hpp"
#include "s2/bytes.hpp"
#include "s2/error.hpp"
#include "s2/s2_extension.hpp"

namespace s2 {

inline constexpr std::uint8_t kS2Magic0 = 0x53;
inline constexpr std::uint8_t kS2Magic1 = 0x32;
inline constexpr std::uint8_t kS2Version = 1;
inline constexpr std::size_t kS2HeaderSize = 14;
inline constexpr std::uint8_t kZWaveBroadcastNode = 0xFF;

enum class FrameKind : std::uint8_t {
    Unicast = 0,
    Multicast = 1
};

struct S2FrameHeader {
    std::uint8_t version = kS2Version;
    FrameKind kind = FrameKind::Unicast;
    std::uint32_t home_id = 0;
    std::uint8_t source_node = 0;
    std::uint8_t destination_node = 0;
    std::uint8_t sequence = 0;
    std::uint16_t message_length = 0;
};

struct S2AadInput {
    std::uint8_t sender_node_id = 0;
    std::uint8_t receiver_node_id = 0;
    std::uint32_t home_id = 0;
    std::uint16_t message_length = 0;
    std::uint8_t sequence_number = 0;
    std::uint8_t key_bits = 0;
    FrameKind kind = FrameKind::Unicast;
    ByteSpan extension_bytes;
};

struct ParsedS2Frame {
    S2FrameHeader header;
    S2Extension extension;
    ByteVector extension_bytes;
    ByteVector ciphertext;
    CcmTag tag{};
};

ByteVector encodeS2Aad(const S2AadInput& input);

S2Status encodeS2Frame(const S2FrameHeader& header, ByteSpan extension_bytes,
                      ByteSpan ciphertext, const CcmTag& tag, ByteVector& wire);

S2Status parseS2Frame(ByteSpan wire, ParsedS2Frame& frame);

}  // namespace s2
