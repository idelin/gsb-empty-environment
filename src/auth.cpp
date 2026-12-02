#include "lmp/auth.hpp"

#include <cstring>
#include <stdexcept>

namespace lmp {

void AuthKeyStore::addKey(uint32_t key_id, const uint8_t* secret,
                         std::size_t secret_len) {
    AuthKey key;
    key.key_id = key_id;
    if (secret != nullptr && secret_len != 0U) {
        key.secret.assign(secret, secret + secret_len);
    }
    keys_.push_back(std::move(key));
}

void AuthKeyStore::addKey(uint32_t key_id,
                         const std::vector<uint8_t>& secret) {
    addKey(key_id, secret.data(), secret.size());
}

void AuthKeyStore::addKey(uint32_t key_id, const std::string& secret) {
    addKey(key_id, reinterpret_cast<const uint8_t*>(secret.data()),
           secret.size());
}

const std::vector<uint8_t>* AuthKeyStore::findKey(uint32_t key_id) const {
    for (const AuthKey& key : keys_) {
        if (key.key_id == key_id) {
            return &key.secret;
        }
    }
    return nullptr;
}

bool AuthKeyStore::hasKey(uint32_t key_id) const {
    return findKey(key_id) != nullptr;
}

Sha256Digest AuthKeyStore::computeDigest(const uint8_t* packet,
                                         std::size_t packet_len,
                                         std::size_t digest_offset,
                                         const std::vector<uint8_t>& secret) const {
    // Canonical signed bytes: work on a copy and clear the digest area before
    // running HMAC-SHA256, so the embedded digest never covers itself.
    std::vector<uint8_t> canonical(packet, packet + packet_len);
    if (digest_offset + wire::kAuthDigestSize <= canonical.size()) {
        std::memset(canonical.data() + digest_offset, 0,
                    wire::kAuthDigestSize);
    }
    return hmacSha256(secret.data(), secret.size(),
                       canonical.data(), canonical.size());
}

bool AuthKeyStore::verify(const uint8_t* packet, std::size_t packet_len,
                          const wire::ParsedMessage& message) const {
    if (packet == nullptr || !message.auth.present) {
        return false;
    }
    const std::size_t authenticated_len =
        static_cast<std::size_t>(message.header.length);
    if (authenticated_len == 0U || authenticated_len > packet_len) {
        return false;
    }
    const std::vector<uint8_t>* secret = findKey(message.auth.key_id);
    if (secret == nullptr || secret->empty()) {
        return false;
    }
    if (message.auth.digest_offset + wire::kAuthDigestSize >
        authenticated_len) {
        return false;
    }

    const Sha256Digest expected = computeDigest(
        packet, authenticated_len, message.auth.digest_offset, *secret);
    return constantTimeEqual(expected.data(), message.auth.digest.data(),
                             wire::kAuthDigestSize);
}

bool AuthKeyStore::verify(const std::vector<uint8_t>& packet,
                          const wire::ParsedMessage& message) const {
    return verify(packet.data(), packet.size(), message);
}

void AuthKeyStore::sign(std::vector<uint8_t>& packet, uint32_t key_id) const {
    wire::ParsedMessage parsed;
    const wire::ParseError error = wire::parseMessage(packet, parsed);
    if (error != wire::ParseError::None || !parsed.auth.present) {
        throw std::invalid_argument("cannot sign packet without an AUTH object");
    }
    const std::vector<uint8_t>* secret = findKey(key_id);
    if (secret == nullptr || secret->empty()) {
        throw std::invalid_argument("unknown AUTH key id");
    }
    if (parsed.auth.key_id != key_id) {
        throw std::invalid_argument("AUTH object Key ID does not match sign key");
    }

    const std::size_t message_len = static_cast<std::size_t>(parsed.header.length);
    const Sha256Digest digest = computeDigest(
        packet.data(), message_len, parsed.auth.digest_offset, *secret);
    std::memcpy(packet.data() + parsed.auth.digest_offset, digest.data(),
                wire::kAuthDigestSize);
}

} // namespace lmp
