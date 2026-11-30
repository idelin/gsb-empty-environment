#include "wg/cookie.hpp"

#include <cstring>

namespace wg {
namespace {

constexpr char kLabelMac1[] = "mac1----";
constexpr char kLabelCookie[] = "cookie--";

Key labeled_hash(const Hash32& hash, const char* label,
                 std::size_t label_size, const Key& public_key) {
    std::array<std::uint8_t, 8U + kKeySize> input{};
    std::memcpy(input.data(), label, label_size);
    std::memcpy(input.data() + label_size, public_key.data(),
                public_key.size());
    Key out{};
    hash.hash(out.data(), input.data(), input.size());
    secure_zero(input.data(), input.size());
    return out;
}

}  // namespace

SourceEndpoint SourceEndpoint::ipv4(
    const std::array<std::uint8_t, 4>& address, std::uint16_t port) noexcept {
    SourceEndpoint endpoint;
    std::memcpy(endpoint.address.data(), address.data(), address.size());
    endpoint.address_length = 4;
    endpoint.port = port;
    return endpoint;
}

SourceEndpoint SourceEndpoint::ipv6(
    const std::array<std::uint8_t, 16>& address,
    std::uint16_t port) noexcept {
    SourceEndpoint endpoint;
    endpoint.address = address;
    endpoint.address_length = 16;
    endpoint.port = port;
    return endpoint;
}

std::vector<std::uint8_t> SourceEndpoint::serialize() const {
    std::vector<std::uint8_t> bytes;
    bytes.reserve(1U + static_cast<std::size_t>(address_length) + 2U);
    bytes.push_back(address_length);
    const std::size_t length =
        (address_length <= address.size()) ? address_length : address.size();
    bytes.insert(bytes.end(), address.begin(),
                 address.begin() + static_cast<std::ptrdiff_t>(length));
    bytes.push_back(static_cast<std::uint8_t>((port >> 8U) & 0xFFU));
    bytes.push_back(static_cast<std::uint8_t>(port & 0xFFU));
    return bytes;
}

Key derive_mac1_key(const Hash32& hash,
                    const Key& receiver_static_public) {
    return labeled_hash(hash, kLabelMac1, sizeof(kLabelMac1) - 1U,
                        receiver_static_public);
}

Key derive_cookie_key(const Hash32& hash,
                      const Key& receiver_static_public) {
    return labeled_hash(hash, kLabelCookie, sizeof(kLabelCookie) - 1U,
                        receiver_static_public);
}

Mac compute_mac1(const Hash32& hash, const Key& receiver_static_public,
                 ByteSpan message_without_mac2) {
    Key key = derive_mac1_key(hash, receiver_static_public);
    Mac mac{};
    hash.keyed_hash(mac.data(), mac.size(), key.data(), key.size(),
                    message_without_mac2.data, message_without_mac2.size);
    secure_zero(key.data(), key.size());
    return mac;
}

Mac compute_mac2(const Hash32& hash, const Mac& cookie,
                 ByteSpan message_without_mac2) {
    Mac mac{};
    hash.keyed_hash(mac.data(), mac.size(), cookie.data(), cookie.size(),
                    message_without_mac2.data, message_without_mac2.size);
    return mac;
}

bool verify_mac1(const Hash32& hash, const Key& receiver_static_public,
                 ByteSpan packet, std::size_t mac1_offset) noexcept {
    if (packet.size < mac1_offset + kMacSize) {
        return false;
    }
    const Mac expected =
        compute_mac1(hash, receiver_static_public,
                     ByteSpan(packet.data, mac1_offset));
    return constant_time_equal(expected.data(), packet.data + mac1_offset,
                               kMacSize);
}

bool verify_mac2(const Hash32& hash, const Mac& cookie, ByteSpan packet,
                 std::size_t mac2_offset) noexcept {
    if (packet.size < mac2_offset + kMacSize) {
        return false;
    }
    const Mac expected =
        compute_mac2(hash, cookie, ByteSpan(packet.data, mac2_offset));
    return constant_time_equal(expected.data(), packet.data + mac2_offset,
                               kMacSize);
}

CookieChecker::CookieChecker(const CryptoSuite& crypto,
                             const Key& local_static_public,
                             std::uint64_t now_ms)
    : crypto_(crypto), local_static_public_(local_static_public) {
    refresh(now_ms);
}

CookieChecker::~CookieChecker() {
    secure_zero(secret_.data(), secret_.size());
}

void CookieChecker::refresh(std::uint64_t now_ms) {
    if (!initialized_) {
        crypto_.random->fill(secret_.data(), secret_.size());
        secret_birth_ms_ = now_ms;
        initialized_ = true;
        ++generation_;
        return;
    }
    if (now_ms >= secret_birth_ms_ &&
        now_ms - secret_birth_ms_ >= kCookieRotationMs) {
        secure_zero(secret_.data(), secret_.size());
        crypto_.random->fill(secret_.data(), secret_.size());
        secret_birth_ms_ = now_ms;
        ++generation_;
    }
}

bool CookieChecker::verify_mac1(ByteSpan packet,
                                std::size_t mac1_offset) const {
    return wg::verify_mac1(*crypto_.hash, local_static_public_, packet,
                           mac1_offset);
}

Mac CookieChecker::cookie_for(const SourceEndpoint& source,
                              std::uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    refresh(now_ms);
    const std::vector<std::uint8_t> endpoint = source.serialize();
    Mac cookie{};
    crypto_.hash->keyed_hash(cookie.data(), cookie.size(), secret_.data(),
                             secret_.size(), endpoint.data(), endpoint.size());
    return cookie;
}

bool CookieChecker::verify_mac2(ByteSpan packet, std::size_t mac2_offset,
                                const SourceEndpoint& source,
                                std::uint64_t now_ms) {
    const Mac cookie = cookie_for(source, now_ms);
    return wg::verify_mac2(*crypto_.hash, cookie, packet, mac2_offset);
}

std::vector<std::uint8_t> CookieChecker::make_cookie_reply(
    const Mac& incoming_mac1, std::uint32_t receiver_index,
    const SourceEndpoint& source, std::uint64_t now_ms) {
    CookieReply reply;
    reply.receiver_index = receiver_index;
    crypto_.random->fill(reply.nonce.data(), reply.nonce.size());

    const Mac cookie = cookie_for(source, now_ms);
    Key key = derive_cookie_key(*crypto_.hash, local_static_public_);
    crypto_.aead->xseal(reply.encrypted_cookie.data(), key,
                        reply.nonce.data(), incoming_mac1.data(),
                        incoming_mac1.size(), cookie.data(), cookie.size());
    secure_zero(key.data(), key.size());
    return reply.serialize();
}

bool decrypt_cookie_reply(const CryptoSuite& crypto,
                          const Key& responder_static_public,
                          ByteSpan reply_bytes, const Mac& sent_mac1,
                          Mac& cookie_out) {
    CookieReply reply;
    if (!CookieReply::parse(reply_bytes, reply)) {
        return false;
    }
    Key key =
        derive_cookie_key(*crypto.hash, responder_static_public);
    Mac cookie{};
    const bool ok = crypto.aead->xopen(
        cookie.data(), key, reply.nonce.data(), sent_mac1.data(),
        sent_mac1.size(), reply.encrypted_cookie.data(),
        reply.encrypted_cookie.size());
    secure_zero(key.data(), key.size());
    if (!ok) {
        return false;
    }
    cookie_out = cookie;
    return true;
}

}  // namespace wg
