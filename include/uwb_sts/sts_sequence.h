#pragma once

#include "uwb_sts/drbg.h"
#include "uwb_sts/sts_config.h"

#include <cstdint>
#include <vector>

namespace uwb_sts {

// Derive the complete frame STS byte sequence. Blocks are produced in segment
// order: the global block stream for counters
// V_lower .. V_lower + totalStsBlocks - 1 is concatenated and partitioned
// according to each segment's sts_blocks count.
std::vector<std::uint8_t> buildFrameSts(const Aes128Key& session_key,
                                         const VUpper& v_upper,
                                         std::uint32_t v_lower,
                                         const StsFrameConfig& config);

// Constant-time sequence comparison (length mismatch is reported directly).
bool verifyStsSequence(const std::vector<std::uint8_t>& expected,
                       const std::vector<std::uint8_t>& captured);

// Sender-side material for one ranging frame.
struct StsFrameMaterial {
    StsFrameConfig config;
    VUpper v_upper{};
    std::uint32_t v_lower = 0;
    std::vector<std::uint8_t> sts;
};

StsFrameMaterial createStsFrame(const Aes128Key& session_key,
                                 const VUpper& v_upper,
                                 std::uint32_t v_lower,
                                 const StsFrameConfig& config);

} // namespace uwb_sts
