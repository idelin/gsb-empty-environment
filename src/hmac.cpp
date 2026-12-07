#include "bissca/hmac.hpp"

#include "bissca/sha256.hpp"

#include <cstring>

namespace bissca {
namespace {

constexpr size_t HMAC_BLOCK = Sha256::BLOCK_SIZE; // 64

Bytes normalizedKey(const Bytes& key) {
    if (key.size() <= HMAC_BLOCK) return key;
    return sha256(key);
}

} // namespace

Bytes hmacSha256(const uint8_t* key, size_t keyLen,
                 const uint8_t* message, size_t messageLen) {
    Bytes rawKey(key, key + keyLen);
    Bytes norm = normalizedKey(rawKey);

    uint8_t ipad[HMAC_BLOCK];
    uint8_t opad[HMAC_BLOCK];
    std::memset(ipad, 0, HMAC_BLOCK);
    std::memset(opad, 0, HMAC_BLOCK);
    std::memcpy(ipad, norm.data(), norm.size());
    std::memcpy(opad, norm.data(), norm.size());
    for (size_t i = 0; i < HMAC_BLOCK; ++i) {
        ipad[i] ^= 0x36;
        opad[i] ^= 0x5c;
    }

    Sha256 inner;
    inner.update(ipad, HMAC_BLOCK);
    inner.update(message, messageLen);
    Bytes innerDigest = inner.final();

    Sha256 outer;
    outer.update(opad, HMAC_BLOCK);
    outer.update(innerDigest);
    return outer.final();
}

Bytes hmacSha256(const Bytes& key, const Bytes& message) {
    return hmacSha256(key.data(), key.size(), message.data(), message.size());
}

} // namespace bissca
