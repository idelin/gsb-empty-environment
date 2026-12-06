#include "gpon/gem_cipher.hpp"

namespace gponsec {

GemPayloadCipher::GemPayloadCipher(const Key128& key, uint64_t generation) {
    rekey(key, generation);
}

void GemPayloadCipher::rekey(const Key128& key, uint64_t generation) {
    key_.assign(key);
    cipher_.zeroize();
    cipher_.setKey128(key);
    generation_ = generation;
    ready_ = true;
}

void GemPayloadCipher::clearKey() {
    key_.zeroize();
    cipher_.zeroize();
    generation_ = 0;
    ready_ = false;
}

std::vector<uint8_t> GemPayloadCipher::crypt(const uint8_t* payload,
                                               size_t length,
                                               const GemCounterContext& context) const {
    std::vector<uint8_t> output(length);
    if (length == 0) {
        return output;
    }
    if (!ready_) {
        return output; // caller checks hasKey(); never silently encrypt with zero key
    }
    const std::array<uint8_t, 16> counter = gponCounterBlock(context.sfc, context.anchorIfc);
    aesCtrXor(cipher_, counter.data(), payload, length, output.data());
    return output;
}

std::vector<uint8_t> GemPayloadCipher::crypt(const std::vector<uint8_t>& payload,
                                               const GemCounterContext& context) const {
    return crypt(payload.data(), payload.size(), context);
}

std::vector<uint8_t> cryptGponGemPayload(const Key128& key,
                                           const uint8_t* payload,
                                           size_t length,
                                           const GemCounterContext& context) {
    GemPayloadCipher cipher(key);
    return cipher.crypt(payload, length, context);
}

} // namespace gponsec
