#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "gpon/aes.hpp"
#include "gpon/counter.hpp"
#include "gpon/secure.hpp"

namespace gponsec {

// Counter synchronization context for one GEM frame.
//
// `sfc`        : superframe counter of the GTC frame carrying this GEM frame
//               (from the downstream Ident field, already monotonic-validated).
// `anchorIfc` : intra-frame counter sampled at the first byte of the GEM
//               header, i.e. floor(gemHeaderByteOffsetFromGtcFrameStart / 4).
//
// The engine derives the G.984.3 initial counter block from this pair and
// runs standard AES-CTR over the GEM payload only (GEM header is never
// encrypted). OLT and ONU reconstruct identical keystreams because they
// share the same SFC and frame position.
struct GemCounterContext {
    uint32_t sfc = 0;
    uint16_t anchorIfc = 0;
};

inline GemCounterContext makeGemContext(uint32_t sfc, uint32_t gemHeaderByteOffset) {
    return GemCounterContext{sfc, ifcFromByteOffset(gemHeaderByteOffset)};
}

// Key-bound GEM payload cipher. CTR is symmetric: the same crypt() call
// encrypts on the OLT transmit side and decrypts on the ONU receive side.
// The embedded AES schedule is zeroized on rekey/destruction.
class GemPayloadCipher {
public:
    GemPayloadCipher() = default;
    explicit GemPayloadCipher(const Key128& key, uint64_t generation = 0);

    GemPayloadCipher(const GemPayloadCipher&) = delete;
    GemPayloadCipher& operator=(const GemPayloadCipher&) = delete;

    ~GemPayloadCipher() = default;

    void rekey(const Key128& key, uint64_t generation);
    void clearKey();

    bool hasKey() const { return ready_; }
    uint64_t generation() const { return generation_; }

    // XOR-keystream transformation of `length` payload bytes. Input and
    // output must not alias.
    std::vector<uint8_t> crypt(const uint8_t* payload, size_t length,
                               const GemCounterContext& context) const;
    std::vector<uint8_t> crypt(const std::vector<uint8_t>& payload,
                               const GemCounterContext& context) const;

    // Builds the exact initial AES counter block for the context.
    std::array<uint8_t, 16> initialCounterBlock(const GemCounterContext& context) const {
        return gponCounterBlock(context.sfc, context.anchorIfc);
    }

private:
    SecureKey key_;
    Aes cipher_;
    uint64_t generation_ = 0;
    bool ready_ = false;
};

// One-shot helper for tests and simple callers.
std::vector<uint8_t> cryptGponGemPayload(const Key128& key,
                                          const uint8_t* payload,
                                          size_t length,
                                          const GemCounterContext& context);

} // namespace gponsec
