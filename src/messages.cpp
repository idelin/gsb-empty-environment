#include "wg/messages.hpp"

#include <cstring>

namespace wg {

bool HandshakeInitiation::parse(ByteSpan packet,
                                HandshakeInitiation& out) noexcept {
    if (packet.size != kInitiationSize ||
        message_type(packet) != kMessageInitiation) {
        return false;
    }
    out.sender_index = read_u32_le(packet.data + 4U);
    std::memcpy(out.ephemeral.data(), packet.data + 8U, out.ephemeral.size());
    std::memcpy(out.encrypted_static.data(), packet.data + 40U,
                out.encrypted_static.size());
    std::memcpy(out.encrypted_timestamp.data(), packet.data + 88U,
                out.encrypted_timestamp.size());
    std::memcpy(out.mac1.data(), packet.data + kInitiationMac1Offset,
                out.mac1.size());
    std::memcpy(out.mac2.data(), packet.data + kInitiationMac2Offset,
                out.mac2.size());
    return true;
}

std::vector<std::uint8_t> HandshakeInitiation::serialize() const {
    std::vector<std::uint8_t> packet(kInitiationSize, 0);
    write_u32_le(packet.data(), kMessageInitiation);
    write_u32_le(packet.data() + 4U, sender_index);
    std::memcpy(packet.data() + 8U, ephemeral.data(), ephemeral.size());
    std::memcpy(packet.data() + 40U, encrypted_static.data(),
                encrypted_static.size());
    std::memcpy(packet.data() + 88U, encrypted_timestamp.data(),
                encrypted_timestamp.size());
    std::memcpy(packet.data() + kInitiationMac1Offset, mac1.data(),
                mac1.size());
    std::memcpy(packet.data() + kInitiationMac2Offset, mac2.data(),
                mac2.size());
    return packet;
}

bool HandshakeResponse::parse(ByteSpan packet,
                              HandshakeResponse& out) noexcept {
    if (packet.size != kResponseSize ||
        message_type(packet) != kMessageResponse) {
        return false;
    }
    out.sender_index = read_u32_le(packet.data + 4U);
    out.receiver_index = read_u32_le(packet.data + 8U);
    std::memcpy(out.ephemeral.data(), packet.data + 12U, out.ephemeral.size());
    std::memcpy(out.encrypted_empty.data(), packet.data + 44U,
                out.encrypted_empty.size());
    std::memcpy(out.mac1.data(), packet.data + kResponseMac1Offset,
                out.mac1.size());
    std::memcpy(out.mac2.data(), packet.data + kResponseMac2Offset,
                out.mac2.size());
    return true;
}

std::vector<std::uint8_t> HandshakeResponse::serialize() const {
    std::vector<std::uint8_t> packet(kResponseSize, 0);
    write_u32_le(packet.data(), kMessageResponse);
    write_u32_le(packet.data() + 4U, sender_index);
    write_u32_le(packet.data() + 8U, receiver_index);
    std::memcpy(packet.data() + 12U, ephemeral.data(), ephemeral.size());
    std::memcpy(packet.data() + 44U, encrypted_empty.data(),
                encrypted_empty.size());
    std::memcpy(packet.data() + kResponseMac1Offset, mac1.data(),
                mac1.size());
    std::memcpy(packet.data() + kResponseMac2Offset, mac2.data(),
                mac2.size());
    return packet;
}

bool CookieReply::parse(ByteSpan packet, CookieReply& out) noexcept {
    if (packet.size != kCookieReplySize ||
        message_type(packet) != kMessageCookieReply) {
        return false;
    }
    out.receiver_index = read_u32_le(packet.data + 4U);
    std::memcpy(out.nonce.data(), packet.data + kCookieNonceOffset,
                out.nonce.size());
    std::memcpy(out.encrypted_cookie.data(),
                packet.data + kCookieEncryptedOffset,
                out.encrypted_cookie.size());
    return true;
}

std::vector<std::uint8_t> CookieReply::serialize() const {
    std::vector<std::uint8_t> packet(kCookieReplySize, 0);
    write_u32_le(packet.data(), kMessageCookieReply);
    write_u32_le(packet.data() + 4U, receiver_index);
    std::memcpy(packet.data() + kCookieNonceOffset, nonce.data(),
                nonce.size());
    std::memcpy(packet.data() + kCookieEncryptedOffset,
                encrypted_cookie.data(), encrypted_cookie.size());
    return packet;
}

}  // namespace wg
