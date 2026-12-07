#include "dmrpsync/lfsr32.hpp"

namespace dmrpsync {

uint32_t MiLfsr::advance(uint32_t mi) {
    uint32_t shifted = mi << 1; // x*S; the x^32 term is dropped by width
    if ((mi & TOP_BIT) != 0) {
        shifted ^= FEEDBACK_MASK; // subtract P's low-degree terms (XOR in GF(2))
    }
    return shifted;
}

uint32_t MiLfsr::advanceN(uint32_t mi, uint64_t n) {
    for (uint64_t i = 0; i < n; ++i) {
        mi = advance(mi);
    }
    return mi;
}

uint32_t MiLfsr::advanceReference(uint32_t mi) {
    uint64_t value = static_cast<uint64_t>(mi) << 1;
    const uint64_t poly = (1ULL << 32) | (1ULL << 22) | (1ULL << 2) |
                          (1ULL << 1) | (1ULL << 0);
    while ((value & (1ULL << 32)) != 0) {
        value ^= poly;
    }
    return static_cast<uint32_t>(value);
}

SuperframeMiClock::SuperframeMiClock(uint32_t initialMi)
    : initialMi_(initialMi), mi_(initialMi) {}

uint32_t SuperframeMiClock::advanceBoundary() {
    mi_ = MiLfsr::advance(mi_);
    ++frame_;
    return mi_;
}

uint32_t SuperframeMiClock::miAt(uint32_t frame) const {
    return MiLfsr::advanceN(initialMi_, frame);
}

} // namespace dmrpsync
