#include "someipsec/hmac_sha256.hpp"

#include <cstring>

namespace someipsec {
namespace {

constexpr Byte kInnerPad = 0x36;
constexpr Byte kOuterPad = 0x5c;

}  // namespace

HmacSha256::HmacSha256(const Byte* key, std::size_t keySize) {
    normalizedKey_.fill(0);
    if (keySize > normalizedKey_.size()) {
        const Sha256Digest reduced = Sha256::hash(key, keySize);
        std::memcpy(normalizedKey_.data(), reduced.data(), reduced.size());
    } else if (keySize > 0) {
        std::memcpy(normalizedKey_.data(), key, keySize);
    }

    innerPad_.fill(kInnerPad);
    for (std::size_t i = 0; i < normalizedKey_.size(); ++i) {
        innerPad_[i] = static_cast<Byte>(innerPad_[i] ^ normalizedKey_[i]);
    }
    innerHash_.update(innerPad_.data(), innerPad_.size());
}

void HmacSha256::update(const Byte* data, std::size_t size) {
    innerHash_.update(data, size);
}

Sha256Digest HmacSha256::finish() {
    const Sha256Digest innerDigest = innerHash_.finish();

    Sha256 outerHash;
    for (std::size_t i = 0; i < normalizedKey_.size(); ++i) {
        const Byte padded =
            static_cast<Byte>(kOuterPad ^ normalizedKey_[i]);
        outerHash.update(&padded, 1);
    }
    outerHash.update(innerDigest.data(), innerDigest.size());
    return outerHash.finish();
}

Sha256Digest HmacSha256::compute(const Byte* key, std::size_t keySize,
                                 const Byte* data, std::size_t dataSize) {
    HmacSha256 hmac(key, keySize);
    hmac.update(data, dataSize);
    return hmac.finish();
}

bool constantTimeEquals(const Byte* left, const Byte* right,
                        std::size_t size) noexcept {
    Byte difference = 0;
    for (std::size_t i = 0; i < size; ++i) {
        difference = static_cast<Byte>(difference | (left[i] ^ right[i]));
    }
    return difference == 0;
}

}  // namespace someipsec
