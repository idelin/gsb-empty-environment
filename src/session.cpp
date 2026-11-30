#include "wg/session.hpp"

#include "wg/messages.hpp"

#include <cstring>

namespace wg {

TransportSession::TransportSession(const CryptoSuite& crypto,
                                   std::uint32_t local_index,
                                   std::uint32_t remote_index,
                                   const Key& send_key, const Key& recv_key,
                                   std::uint64_t created_ms)
    : crypto_(crypto),
      send_key_(send_key),
      recv_key_(recv_key),
      local_index_(local_index),
      remote_index_(remote_index),
      created_ms_(created_ms),
      valid_(crypto.complete()) {}

TransportSession::~TransportSession() {
    clear();
}

bool TransportSession::usable(std::uint64_t now_ms) {
    if (!valid_) {
        return false;
    }
    if (now_ms >= created_ms_ &&
        now_ms - created_ms_ >= kRejectAfterTimeMs) {
        clear();
        return false;
    }
    return true;
}

std::vector<std::uint8_t> TransportSession::encrypt(ByteSpan plaintext,
                                                    std::uint64_t now_ms) {
    if (!usable(now_ms)) {
        return {};
    }
    if (send_counter_ >= kRejectAfterMessages) {
        clear();
        return {};
    }
    if (plaintext.size >
        static_cast<std::size_t>(
            std::numeric_limits<std::uint64_t>::max() - 32U)) {
        return {};
    }

    const std::uint64_t counter = send_counter_;
    std::vector<std::uint8_t> packet(
        kTransportHeaderSize + plaintext.size + kTagSize, 0);
    write_u32_le(packet.data(), kMessageTransport);
    write_u32_le(packet.data() + 4U, remote_index_);
    write_u64_le(packet.data() + 8U, counter);

    crypto_.aead->seal(packet.data() + kTransportHeaderSize, send_key_,
                       counter, nullptr, 0, plaintext.data,
                       plaintext.size);
    ++send_counter_;
    if (send_counter_ >= kRejectAfterMessages) {
        clear();
    }
    return packet;
}

bool TransportSession::decrypt(ByteSpan packet, std::uint64_t now_ms,
                               std::vector<std::uint8_t>& plaintext) {
    if (!usable(now_ms)) {
        return false;
    }
    if (packet.size < kTransportHeaderSize + kTagSize) {
        return false;
    }
    if (message_type(packet) != kMessageTransport ||
        read_u32_le(packet.data + 4U) != local_index_) {
        return false;
    }

    const std::uint64_t counter = read_u64_le(packet.data + 8U);
    const std::size_t plaintext_size =
        packet.size - kTransportHeaderSize - kTagSize;
    std::vector<std::uint8_t> opened(plaintext_size, 0);
    if (!crypto_.aead->open(opened.data(), recv_key_, counter, nullptr, 0,
                            packet.data + kTransportHeaderSize,
                            packet.size - kTransportHeaderSize)) {
        secure_zero(opened.data(), opened.size());
        return false;
    }

    // Only authenticated frames may terminate the session at the absolute
    // message limit; an unauthenticated high counter must not be a DoS lever.
    if (counter >= kRejectAfterMessages) {
        secure_zero(opened.data(), opened.size());
        clear();
        return false;
    }

    if (!window_.accept(counter)) {
        secure_zero(opened.data(), opened.size());
        return false;
    }
    if (counter + 1U > receive_counter_) {
        receive_counter_ = counter + 1U;
    }
    plaintext.swap(opened);
    if (receive_counter_ >= kRejectAfterMessages) {
        clear();
    }
    return true;
}

bool TransportSession::is_valid(std::uint64_t now_ms) {
    return usable(now_ms);
}

bool TransportSession::key_material_cleared() const noexcept {
    return !valid_ && key_is_zero(send_key_) && key_is_zero(recv_key_);
}

void TransportSession::clear() noexcept {
    secure_zero(send_key_.data(), send_key_.size());
    secure_zero(recv_key_.data(), recv_key_.size());
    send_counter_ = 0;
    receive_counter_ = 0;
    window_.reset();
    valid_ = false;
}

void TransportSession::set_counters_for_testing(
    std::uint64_t send, std::uint64_t receive) noexcept {
    send_counter_ = send;
    receive_counter_ = receive;
}

}  // namespace wg
