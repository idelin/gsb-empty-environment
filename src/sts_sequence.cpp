#include "uwb_sts/sts_sequence.h"

namespace uwb_sts {

std::vector<std::uint8_t> buildFrameSts(const Aes128Key& session_key,
                                         const VUpper& v_upper,
                                         std::uint32_t v_lower,
                                         const StsFrameConfig& config) {
    return deriveStsStream(session_key, v_upper, v_lower, config.totalStsBlocks());
}

bool verifyStsSequence(const std::vector<std::uint8_t>& expected,
                       const std::vector<std::uint8_t>& captured) {
    return constantTimeEqual(expected, captured);
}

StsFrameMaterial createStsFrame(const Aes128Key& session_key,
                                const VUpper& v_upper,
                                std::uint32_t v_lower,
                                const StsFrameConfig& config) {
    StsFrameMaterial material;
    material.config = config;
    material.v_upper = v_upper;
    material.v_lower = v_lower;
    material.sts = buildFrameSts(session_key, v_upper, v_lower, config);
    return material;
}

} // namespace uwb_sts
