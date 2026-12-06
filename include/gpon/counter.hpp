#pragma once

#include <array>
#include <cstdint>

namespace gponsec {

// ITU-T G.984.3 downstream Ident field carries a 30-bit superframe counter
// (SFC) together with the FEC indication and one reserved bit.
constexpr uint32_t GPON_SFC_BITS = 30;
constexpr uint32_t GPON_SFC_MOD = (uint32_t{1} << GPON_SFC_BITS);   // 2^30
constexpr uint32_t GPON_SFC_MASK = GPON_SFC_MOD - 1;               // 0x3FFFFFFF

// The intra-frame counter (IFC) is 16 bits and counts 4-byte words.
constexpr uint32_t GPON_IFC_BITS = 16;
constexpr uint32_t GPON_IFC_MOD = (uint32_t{1} << GPON_IFC_BITS);
constexpr uint16_t GPON_IFC_MASK = static_cast<uint16_t>(GPON_IFC_MOD - 1);

// Canonical GPON downstream physical sync pattern (PSync field).
constexpr uint32_t GPON_PSYNC_PATTERN = 0xB6AB31E0u;

// A point in the synchronized GPON crypto-counter space:
//   upper 30 bits: inter-frame counter == Ident superframe counter
//   lower 16 bits: intra-frame counter (4-byte word index)
struct GponCounter {
    uint32_t sfc = 0;
    uint16_t ifc = 0;
};

// Builds the 128-bit AES input (initial counter block) from a 46-bit GPON
// crypto-counter following G.984.3 clause 12.2: the 46-bit value
// C = (SFC << 16) | IFC is concatenated three times (138 bits), the
// uppermost 10 bits are removed and the remaining 128 bits are packed
// MSB-first into the AES block. OLT and ONU derive the identical block
// from the same SFC and the IFC sampled at the GEM header position.
void buildGponCounterBlock(uint32_t sfc, uint16_t ifc, uint8_t output[16]);
std::array<uint8_t, 16> gponCounterBlock(uint32_t sfc, uint16_t ifc);

// IFC value for a byte offset measured from the start of the downstream
// GTC frame counter origin: the IFC advances once per 4 data bytes.
uint16_t ifcFromByteOffset(uint32_t byteOffset);

// Ident (4 octets, big-endian): bit 31 FEC indication, bit 30 reserved,
// bits 29..0 superframe counter.
uint32_t encodeIdent(uint32_t sfc, bool fecIndication = false, bool reserved = false);
void decodeIdent(uint32_t ident, uint32_t& sfc, bool& fecIndication, bool& reserved);

} // namespace gponsec
