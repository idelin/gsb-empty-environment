#include "ldacs/hmac_sha256.hpp"

#include <cstring>

#include "ldacs/sha256.hpp"

namespace ldacs {

void hmacSha256(const uint8_t* key, size_t keyLength,
                const uint8_t* message, size_t messageLength,
                uint8_t output[HMAC_TAG_SIZE]) {
    uint8_t normalizedKey[64] = {};
    if (keyLength > 64) {
        std::array<uint8_t, 32> digest = Sha256::hash32(key, keyLength);
        std::memcpy(normalizedKey, digest.data(), digest.size());
    } else if (keyLength > 0) {
        std::memcpy(normalizedKey, key, keyLength);
    }

    uint8_t innerPad[64];
    uint8_t outerPad[64];
    for (size_t i = 0; i < 64; ++i) {
        innerPad[i] = static_cast<uint8_t>(normalizedKey[i] ^ 0x36);
        outerPad[i] = static_cast<uint8_t>(normalizedKey[i] ^ 0x5C);
    }

    Sha256 inner;
    inner.update(innerPad, sizeof(innerPad));
    if (messageLength > 0) {
        inner.update(message, messageLength);
    }
    uint8_t innerDigest[32];
    inner.finish(innerDigest);

    Sha256 outer;
    outer.update(outerPad, sizeof(outerPad));
    outer.update(innerDigest, sizeof(innerDigest));
    outer.finish(output);
}

void hmacSha256(const Key32& key, const Bytes& message, MacTag& output) {
    hmacSha256(key.data(), key.size(),
               message.empty() ? nullptr : message.data(), message.size(),
               output.data());
}

bool hmacSha256Verify(const uint8_t* key, size_t keyLength,
                      const uint8_t* message, size_t messageLength,
                      const uint8_t* tag, size_t tagLength) {
    if (tagLength != HMAC_TAG_SIZE) {
        return false;
    }
    uint8_t computed[HMAC_TAG_SIZE];
    hmacSha256(key, keyLength, message, messageLength, computed);
    return constantTimeEqual(computed, tag, HMAC_TAG_SIZE);
}

} // namespace ldacs
