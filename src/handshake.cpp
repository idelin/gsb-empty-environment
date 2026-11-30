#include "wg/handshake.hpp"

#include <cstring>

namespace wg {

HandshakeResponder::HandshakeResponder(const CryptoSuite& crypto,
                                       const StaticKeyPair& local,
                                       const Key& peer_static_public,
                                       const Key& preshared_key,
                                       std::uint64_t now_ms,
                                       std::uint32_t first_index)
    : crypto_(crypto),
      local_(local),
      peer_static_(peer_static_public),
      preshared_key_(preshared_key),
      cookies_(crypto, local.public_key, now_ms),
      next_index_((first_index == 0) ? 1U : first_index) {}

HandshakeResult HandshakeResponder::handle_initiation(
    ByteSpan packet, const SourceEndpoint& source, std::uint64_t now_ms) {
    HandshakeResult result;

    HandshakeInitiation message;
    if (!HandshakeInitiation::parse(packet, message)) {
        return result;
    }
    if (!cookies_.verify_mac1(packet, kInitiationMac1Offset)) {
        return result;
    }
    if (high_load_ &&
        !cookies_.verify_mac2(packet, kInitiationMac2Offset, source,
                              now_ms)) {
        Mac incoming_mac1{};
        std::memcpy(incoming_mac1.data(), packet.data + kInitiationMac1Offset,
                    incoming_mac1.size());
        result.status = HandshakeStatus::CookieReply;
        result.packet = cookies_.make_cookie_reply(
            incoming_mac1, message.sender_index, source, now_ms);
        return result;
    }

    NoiseHandshake handshake(crypto_, local_, peer_static_, preshared_key_);
    Key learned_static{};
    Tai64n timestamp{};
    if (!handshake.consume_initiation(packet, learned_static, timestamp)) {
        return result;
    }
    if (!constant_time_equal(learned_static.data(), peer_static_.data(),
                             learned_static.size())) {
        secure_zero(learned_static.data(), learned_static.size());
        return result;
    }
    if (!replay_.check_and_update(learned_static, timestamp)) {
        secure_zero(learned_static.data(), learned_static.size());
        return result;
    }
    secure_zero(learned_static.data(), learned_static.size());

    const std::uint32_t local_index = next_index_;
    ++next_index_;
    if (next_index_ == 0) {
        next_index_ = 1;
    }

    std::vector<std::uint8_t> response =
        handshake.create_response(local_index);
    if (response.empty()) {
        return result;
    }

    Key send_key{};
    Key recv_key{};
    if (!handshake.take_transport_keys(false, send_key, recv_key)) {
        secure_zero(send_key.data(), send_key.size());
        secure_zero(recv_key.data(), recv_key.size());
        return result;
    }

    result.status = HandshakeStatus::Accepted;
    result.packet = std::move(response);
    result.local_index = local_index;
    result.session = std::make_unique<TransportSession>(
        crypto_, local_index, message.sender_index, send_key, recv_key,
        now_ms);
    secure_zero(send_key.data(), send_key.size());
    secure_zero(recv_key.data(), recv_key.size());
    return result;
}

HandshakeInitiator::HandshakeInitiator(const CryptoSuite& crypto,
                                       const StaticKeyPair& local,
                                       const Key& peer_static_public,
                                       const Key& preshared_key)
    : crypto_(crypto),
      local_(local),
      peer_static_(peer_static_public),
      preshared_key_(preshared_key) {}

std::vector<std::uint8_t> HandshakeInitiator::create_initiation(
    std::uint32_t sender_index, const Tai64n& timestamp) {
    auto handshake = std::make_unique<NoiseHandshake>(
        crypto_, local_, peer_static_, preshared_key_);
    const Mac* cookie = cookie_.has_value() ? &cookie_.value() : nullptr;
    std::vector<std::uint8_t> packet =
        handshake->create_initiation(sender_index, timestamp, cookie);
    if (packet.empty()) {
        return {};
    }

    handshake_ = std::move(handshake);
    sender_index_ = sender_index;
    last_initiation_ = packet;
    std::memcpy(sent_mac1_.data(), packet.data() + kInitiationMac1Offset,
                sent_mac1_.size());
    pending_ = true;
    return packet;
}

std::vector<std::uint8_t> HandshakeInitiator::retransmit_initiation() const {
    if (!pending_ || last_initiation_.size() != kInitiationSize) {
        return {};
    }
    std::vector<std::uint8_t> packet = last_initiation_;
    if (cookie_.has_value()) {
        const Mac mac2 = compute_mac2(
            *crypto_.hash, *cookie_,
            ByteSpan(packet.data(), kInitiationMac2Offset));
        std::memcpy(packet.data() + kInitiationMac2Offset, mac2.data(),
                    mac2.size());
    }
    return packet;
}

std::unique_ptr<TransportSession> HandshakeInitiator::handle_response(
    ByteSpan response, std::uint64_t now_ms) {
    if (!pending_ || !handshake_) {
        return nullptr;
    }
    HandshakeResponse message;
    if (!HandshakeResponse::parse(response, message) ||
        message.receiver_index != sender_index_) {
        return nullptr;
    }
    if (!verify_mac1(*crypto_.hash, local_.public_key, response,
                     kResponseMac1Offset)) {
        return nullptr;
    }
    if (!handshake_->consume_response(response)) {
        return nullptr;
    }

    Key send_key{};
    Key recv_key{};
    if (!handshake_->take_transport_keys(true, send_key, recv_key)) {
        secure_zero(send_key.data(), send_key.size());
        secure_zero(recv_key.data(), recv_key.size());
        return nullptr;
    }

    auto session = std::make_unique<TransportSession>(
        crypto_, sender_index_, message.sender_index, send_key, recv_key,
        now_ms);
    secure_zero(send_key.data(), send_key.size());
    secure_zero(recv_key.data(), recv_key.size());
    handshake_.reset();
    last_initiation_.clear();
    pending_ = false;
    return session;
}

bool HandshakeInitiator::handle_cookie_reply(ByteSpan reply) {
    if (!pending_) {
        return false;
    }
    CookieReply message;
    if (!CookieReply::parse(reply, message) ||
        message.receiver_index != sender_index_) {
        return false;
    }
    Mac cookie{};
    if (!decrypt_cookie_reply(crypto_, peer_static_, reply, sent_mac1_,
                              cookie)) {
        return false;
    }
    cookie_ = cookie;
    return true;
}

}  // namespace wg
