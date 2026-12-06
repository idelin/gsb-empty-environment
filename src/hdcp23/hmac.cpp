#include "hdcp23/hmac.hpp"

#include <cstring>

namespace hdcp23 {

HmacSha256Digest hmac_sha256(const std::uint8_t* key, std::size_t key_length,
                             const std::uint8_t* message, std::size_t message_length) {
    constexpr std::size_t kBlockSize = 64;
    std::array<std::uint8_t, kBlockSize> normalized_key{};

    if (key_length > kBlockSize) {
        const Sha256Digest hashed_key = Sha256::hash(key, key_length);
        std::memcpy(normalized_key.data(), hashed_key.data(), hashed_key.size());
    } else if (key_length != 0) {
        std::memcpy(normalized_key.data(), key, key_length);
    }

    std::array<std::uint8_t, kBlockSize> ipad{};
    std::array<std::uint8_t, kBlockSize> opad{};
    for (std::size_t i = 0; i < kBlockSize; ++i) {
        ipad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x36U);
        opad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x5cU);
    }

    Sha256 inner;
    inner.update(ipad.data(), ipad.size());
    inner.update(message, message_length);
    const Sha256Digest inner_digest = inner.finalize();

    Sha256 outer;
    outer.update(opad.data(), opad.size());
    outer.update(inner_digest.data(), inner_digest.size());
    const HmacSha256Digest result = outer.finalize();

    secure_zero(normalized_key.data(), normalized_key.size());
    secure_zero(ipad.data(), ipad.size());
    secure_zero(opad.data(), opad.size());
    return result;
}

HmacSha256Digest hmac_sha256(const ByteVector& key, const ByteVector& message) {
    return hmac_sha256(key.data(), key.size(), message.data(), message.size());
}

}  // namespace hdcp23
