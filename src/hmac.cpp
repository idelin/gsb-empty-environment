#include "simcrypt/hmac.hpp"

#include <cstring>

namespace simcrypt {

void hmacSha256Raw(const std::uint8_t* key, std::size_t key_length,
                   const std::uint8_t* message, std::size_t message_length,
                   std::uint8_t out[HMAC_SHA256_SIZE]) {
    std::uint8_t normalized_key[sha256::BLOCK_SIZE] = {};
    if (key_length > sha256::BLOCK_SIZE) {
        sha256::hashInto(key, key_length, normalized_key);
    } else if (key_length > 0 && key != nullptr) {
        std::memcpy(normalized_key, key, key_length);
    }

    std::uint8_t inner_pad[sha256::BLOCK_SIZE];
    std::uint8_t outer_pad[sha256::BLOCK_SIZE];
    for (std::size_t i = 0; i < sha256::BLOCK_SIZE; ++i) {
        inner_pad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x36u);
        outer_pad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x5cu);
    }

    std::uint8_t inner_digest[sha256::DIGEST_SIZE];
    sha256::Hasher inner;
    inner.update(inner_pad, sizeof(inner_pad));
    inner.update(message, message_length);
    inner.finalize(inner_digest);

    sha256::Hasher outer;
    outer.update(outer_pad, sizeof(outer_pad));
    outer.update(inner_digest, sizeof(inner_digest));
    outer.finalize(out);
}

Bytes hmacSha256(const Bytes& key, const std::uint8_t* message,
                 std::size_t message_length) {
    Bytes mac(HMAC_SHA256_SIZE);
    hmacSha256Raw(key.empty() ? nullptr : key.data(), key.size(), message,
                  message_length, mac.data());
    return mac;
}

Bytes hmacSha256(const Bytes& key, const Bytes& message) {
    return hmacSha256(key, message.empty() ? nullptr : message.data(),
                      message.size());
}

bool constantTimeEqual(const std::uint8_t* expected,
                       const std::uint8_t* actual, std::size_t length) noexcept {
    if (expected == nullptr || actual == nullptr) {
        return length == 0;
    }
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference = static_cast<std::uint8_t>(difference | (expected[i] ^ actual[i]));
    }
    return difference == 0;
}

bool constantTimeEqual(const Bytes& expected, const Bytes& actual) noexcept {
    if (expected.size() != actual.size()) {
        return false;
    }
    return constantTimeEqual(expected.data(), actual.data(), expected.size());
}

}  // namespace simcrypt
