#pragma once

#include "wg/common.hpp"

namespace wg {

inline constexpr std::uint32_t kMessageInitiation = 1;
inline constexpr std::uint32_t kMessageResponse = 2;
inline constexpr std::uint32_t kMessageCookieReply = 3;
inline constexpr std::uint32_t kMessageTransport = 4;

inline constexpr std::size_t kInitiationSize = 148;
inline constexpr std::size_t kResponseSize = 92;
inline constexpr std::size_t kCookieReplySize = 64;
inline constexpr std::size_t kTransportHeaderSize = 16;

inline constexpr std::size_t kInitiationMac1Offset = 116;
inline constexpr std::size_t kInitiationMac2Offset = 132;
inline constexpr std::size_t kResponseMac1Offset = 60;
inline constexpr std::size_t kResponseMac2Offset = 76;
inline constexpr std::size_t kCookieNonceOffset = 8;
inline constexpr std::size_t kCookieEncryptedOffset = 32;

struct HandshakeInitiation {
    std::uint32_t sender_index = 0;
    std::array<std::uint8_t, 32> ephemeral{};
    std::array<std::uint8_t, 48> encrypted_static{};
    std::array<std::uint8_t, 28> encrypted_timestamp{};
    Mac mac1{};
    Mac mac2{};

    static bool parse(ByteSpan packet, HandshakeInitiation& out) noexcept;
    std::vector<std::uint8_t> serialize() const;
};

struct HandshakeResponse {
    std::uint32_t sender_index = 0;
    std::uint32_t receiver_index = 0;
    std::array<std::uint8_t, 32> ephemeral{};
    std::array<std::uint8_t, 16> encrypted_empty{};
    Mac mac1{};
    Mac mac2{};

    static bool parse(ByteSpan packet, HandshakeResponse& out) noexcept;
    std::vector<std::uint8_t> serialize() const;
};

struct CookieReply {
    std::uint32_t receiver_index = 0;
    std::array<std::uint8_t, 24> nonce{};
    std::array<std::uint8_t, 32> encrypted_cookie{};

    static bool parse(ByteSpan packet, CookieReply& out) noexcept;
    std::vector<std::uint8_t> serialize() const;
};

inline std::uint32_t message_type(ByteSpan packet) noexcept {
    if (packet.size < 4U) {
        return 0;
    }
    return read_u32_le(packet.data);
}

}  // namespace wg
