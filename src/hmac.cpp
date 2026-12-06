#include "bacnet/clause24/hmac.hpp"

#include <cstring>

#include "bacnet/clause24/sha256.hpp"

namespace bacnet::clause24 {

namespace {

constexpr std::size_t kBlockSize = 64;

std::array<Byte, 32> hmacSha256Impl(const Byte* key, std::size_t keyLength,
                                    const Byte* message, std::size_t messageLength) {
    Byte normalizedKey[kBlockSize] = {};
    if (keyLength > kBlockSize) {
        std::array<Byte, 32> hashed = sha256(key, keyLength);
        std::memcpy(normalizedKey, hashed.data(), hashed.size());
    } else if (keyLength != 0) {
        std::memcpy(normalizedKey, key, keyLength);
    }

    Byte ipad[kBlockSize];
    Byte opad[kBlockSize];
    for (std::size_t i = 0; i < kBlockSize; ++i) {
        ipad[i] = static_cast<Byte>(normalizedKey[i] ^ 0x36u);
        opad[i] = static_cast<Byte>(normalizedKey[i] ^ 0x5Cu);
    }

    Sha256 inner;
    inner.update(ipad, kBlockSize);
    inner.update(message, messageLength);
    std::array<Byte, 32> innerDigest = inner.finalize();

    Sha256 outer;
    outer.update(opad, kBlockSize);
    outer.update(innerDigest.data(), innerDigest.size());
    return outer.finalize();
}

} // namespace

std::array<Byte, 32> hmacSha256(const Byte* key, std::size_t keyLength,
                               const Byte* message, std::size_t messageLength) {
    return hmacSha256Impl(key, keyLength, message, messageLength);
}

std::array<Byte, 32> hmacSha256(const Bytes& key, const Bytes& message) {
    return hmacSha256Impl(key.data(), key.size(), message.data(), message.size());
}

std::array<Byte, 32> hmacSha256(const std::array<Byte, 32>& key, ByteView message) {
    return hmacSha256Impl(key.data(), key.size(), message.data(), message.size());
}

std::array<Byte, 16> hmacSha256Truncated128(const Byte* key, std::size_t keyLength,
                                            const Byte* message,
                                            std::size_t messageLength) {
    std::array<Byte, 32> full = hmacSha256Impl(key, keyLength, message, messageLength);
    std::array<Byte, 16> truncated{};
    std::memcpy(truncated.data(), full.data(), truncated.size());
    return truncated;
}

std::array<Byte, 16> hmacSha256Truncated128(const std::array<Byte, 32>& key,
                                              ByteView message) {
    std::array<Byte, 32> full = hmacSha256Impl(key.data(), key.size(),
                                              message.data(), message.size());
    std::array<Byte, 16> truncated{};
    std::memcpy(truncated.data(), full.data(), truncated.size());
    return truncated;
}

} // namespace bacnet::clause24
