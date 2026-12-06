#include "shim6/hmac.hpp"

#include <algorithm>

namespace shim6 {

Sha256Digest hmacSha256(const std::uint8_t* key, std::size_t key_length,
                        const std::uint8_t* message, std::size_t message_length) {
    constexpr std::size_t kBlockSize = Sha256::kBlockSize;
    Bytes normalized_key(kBlockSize, 0);

    if (key_length > kBlockSize) {
        Sha256Digest key_digest = Sha256::hash(key, key_length);
        std::copy(key_digest.begin(), key_digest.end(), normalized_key.begin());
    } else if (key_length > 0) {
        std::copy(key, key + key_length, normalized_key.begin());
    }

    Bytes inner_padded(kBlockSize, 0);
    Bytes outer_padded(kBlockSize, 0);
    for (std::size_t i = 0; i < kBlockSize; ++i) {
        inner_padded[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x36U);
        outer_padded[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x5cU);
    }

    Bytes inner_message = inner_padded;
    appendRaw(inner_message, message, message_length);
    Sha256Digest inner_digest = Sha256::hash(inner_message);

    Bytes outer_message = outer_padded;
    appendRaw(outer_message, inner_digest.data(), inner_digest.size());
    return Sha256::hash(outer_message);
}

Sha256Digest hmacSha256(const Bytes& key, const Bytes& message) {
    return hmacSha256(key.data(), key.size(), message.data(), message.size());
}

Bytes hmacSha256Bytes(const Bytes& key, const Bytes& message) {
    Sha256Digest digest = hmacSha256(key, message);
    return Bytes(digest.begin(), digest.end());
}

} // namespace shim6
