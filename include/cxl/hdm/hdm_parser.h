#pragma once

#include <cstdint>
#include <vector>

#include "cxl/hdm/hdm_bits.h"
#include "cxl/hdm/hdm_types.h"

namespace cxl {
namespace hdm {

// ---- Register offsets (CXL 2.0/3.0, HDM Decoder Capability DVSEC) -------

constexpr unsigned OFF_CAP_HEADER_0 = 0x00;   // DVSEC Vendor ID / ID
constexpr unsigned OFF_CAP_HEADER_1 = 0x04;   // DVSEC ID / Rev / Length
constexpr unsigned OFF_HDM_GLOBAL_CTRL = 0x08;
constexpr unsigned OFF_HDM_GLOBAL_STATUS = 0x0C;
constexpr unsigned OFF_DECODER_BLOCKS = 0x10;
constexpr unsigned DECODER_BLOCK_SIZE = 0x20;  // 32 bytes per decoder

constexpr unsigned OFF_DEC_BASE_LO = 0x00;
constexpr unsigned OFF_DEC_BASE_HI = 0x04;
constexpr unsigned OFF_DEC_SIZE_LO = 0x08;
constexpr unsigned OFF_DEC_SIZE_HI = 0x0C;
constexpr unsigned OFF_DEC_CTRL = 0x10;
constexpr unsigned OFF_DEC_DPA_RESERVED = 0x14;
constexpr unsigned OFF_DEC_TARGET_LIST_LO = 0x18;
constexpr unsigned OFF_DEC_TARGET_LIST_HI = 0x1C;

// ---- HDM Decoder Control register bit layout (little-endian) -------------

constexpr unsigned CTRL_IG_LSB = 0;
constexpr unsigned CTRL_IG_WIDTH = 4;
constexpr unsigned CTRL_IW_LSB = 4;
constexpr unsigned CTRL_IW_WIDTH = 3;
constexpr unsigned CTRL_TARGET_TYPE_LSB = 8;
constexpr unsigned CTRL_TARGET_TYPE_WIDTH = 1;
constexpr unsigned CTRL_COMMIT_LSB = 12;
constexpr unsigned CTRL_COMMITTING_LSB = 13;
constexpr unsigned CTRL_COMMITTED_LSB = 14;
constexpr unsigned CTRL_LOCK_ON_COMMIT_LSB = 15;
constexpr unsigned CTRL_COMMIT_TIMEOUT_LSB = 16;
constexpr unsigned CTRL_COMMIT_TIMEOUT_WIDTH = 9;
constexpr unsigned CTRL_ERROR_LSB = 28;
constexpr unsigned CTRL_ERROR_WIDTH = 2;

// RsvdP/Rsvd bits of the Control register: 9:11 (around Target Type),
// 25:27 (between Commit Timeout and Error) and 30:31 (top of Error).
constexpr std::uint32_t CTRL_RESERVED_MASK = 0xCE000E00u;

// ---- Global Control / Status ---------------------------------------------

constexpr unsigned GLOBAL_CTRL_HDM_DECODER_ENABLE_LSB = 0;
constexpr unsigned GLOBAL_STATUS_HDM_DECODER_ENABLE_LSB = 0;

// ---- Capability header ----------------------------------------------------

constexpr unsigned CAP_HDR1_DVSEC_ID_LSB = 0;
constexpr unsigned CAP_HDR1_DVSEC_ID_WIDTH = 16;
constexpr unsigned CAP_HDR1_REV_LSB = 16;
constexpr unsigned CAP_HDR1_REV_WIDTH = 4;
constexpr unsigned CAP_HDR1_LENGTH_LSB = 20;
constexpr unsigned CAP_HDR1_LENGTH_WIDTH = 12;

constexpr unsigned HDR_MAX_SUPPORTED_REV = 3;

struct DecoderControlFields {
    std::uint8_t interleave_granularity = 0;  // raw IG code (0..15)
    std::uint8_t interleave_ways = 0;         // raw IW code (0..7)
    std::uint8_t target_type = 0;
    bool commit = false;
    bool committing = false;
    bool committed = false;
    bool lock_on_commit = false;
    std::uint16_t commit_timeout = 0;
    std::uint8_t error = 0;
    bool reserved_bits_set = false;
};

struct DecoderConfig {
    int index = -1;
    std::uint64_t hpa_base = 0;
    std::uint64_t hpa_size = 0;
    std::uint32_t raw_control = 0;
    DecoderControlFields control{};
    // Two 64-bit words form the 128-bit target list (port bit mask).
    std::uint64_t target_list_low = 0;
    std::uint64_t target_list_high = 0;

    std::uint64_t targetListMask() const {
        // Only 64 target ports are defined by the Target List registers.
        return target_list_low;
    }
    unsigned targetCount() const {
        return popcount64(target_list_low) +
               popcount64(target_list_high);
    }
};

struct HdmCapability {
    std::uint16_t vendor_id = 0;
    std::uint16_t dvsec_id = 0;
    std::uint8_t revision = 0;
    std::uint16_t cap_length = 0;
    bool decoder_enable = false;
    std::vector<DecoderConfig> decoders;
};

// Decode one 32-bit Control register value into named fields.
DecoderControlFields decodeControl(std::uint32_t raw);

// Encode named fields back into the raw 32-bit Control register value.
std::uint32_t encodeControl(const DecoderControlFields& fields);

// Number of bytes required to hold the register image of `decoder_count`
// decoders (capability header plus per-decoder 32-byte blocks).
std::size_t requiredImageSize(unsigned decoder_count);

// Parse a little-endian HDM Decoder Capability register image.
HdmResult<HdmCapability> parseHdmImage(const Byte* image,
                                       std::size_t image_size);

// Build a minimal register image from a parsed capability (handy for tests
// and for firmware that has to re-emit a sanitized image).
std::vector<Byte> buildHdmImage(const HdmCapability& cap);

// ---- IG / IW code helpers ------------------------------------------------

// IG code n -> 256B * 2^n. Only codes 0..15 are defined; returns 0 for
// unsupported codes.
std::uint64_t interleaveGranularityBytes(std::uint8_t ig_code);

// IW raw code -> number of interleave ways. Returns 0 for reserved codes.
unsigned interleaveWaysCount(std::uint8_t iw_code);

// Legal raw IW codes: 0,1,2,3,4 (1/2/4/8/16) and 5,6,7 (3/6/12).
bool isValidInterleaveWaysCode(std::uint8_t iw_code);

}  // namespace hdm
}  // namespace cxl
