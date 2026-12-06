#include "gpon/counter.hpp"

#include <cstring>

namespace gponsec {

void buildGponCounterBlock(uint32_t sfc, uint16_t ifc, uint8_t output[16]) {
    if (output == nullptr) {
        return;
    }
    const uint64_t counter46 =
        (static_cast<uint64_t>(sfc & GPON_SFC_MASK) << GPON_IFC_BITS) |
        static_cast<uint64_t>(ifc & GPON_IFC_MASK);

    std::array<uint8_t, 16> block{};
    int outputBit = 0;
    int streamBit = 0;

    // Emit three copies of the 46-bit counter, MSB first. The first 10 bits
    // of the resulting 138-bit stream are discarded ("delete uppermost
    // 10 bits"); the following 128 bits form the AES counter block.
    for (int copy = 0; copy < 3; ++copy) {
        for (int bit = 45; bit >= 0; --bit, ++streamBit) {
            const bool set = ((counter46 >> bit) & 1ULL) != 0;
            if (streamBit >= 10) {
                if (set) {
                    block[outputBit >> 3] |= static_cast<uint8_t>(0x80u >> (outputBit & 7));
                }
                ++outputBit;
            }
        }
    }

    std::memcpy(output, block.data(), block.size());
}

std::array<uint8_t, 16> gponCounterBlock(uint32_t sfc, uint16_t ifc) {
    std::array<uint8_t, 16> block{};
    buildGponCounterBlock(sfc, ifc, block.data());
    return block;
}

uint16_t ifcFromByteOffset(uint32_t byteOffset) {
    return static_cast<uint16_t>((byteOffset / 4u) & GPON_IFC_MASK);
}

uint32_t encodeIdent(uint32_t sfc, bool fecIndication, bool reserved) {
    uint32_t ident = sfc & GPON_SFC_MASK;
    if (fecIndication) {
        ident |= 0x80000000u;
    }
    if (reserved) {
        ident |= 0x40000000u;
    }
    return ident;
}

void decodeIdent(uint32_t ident, uint32_t& sfc, bool& fecIndication, bool& reserved) {
    fecIndication = (ident & 0x80000000u) != 0;
    reserved = (ident & 0x40000000u) != 0;
    sfc = ident & GPON_SFC_MASK;
}

} // namespace gponsec
