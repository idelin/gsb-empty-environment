#pragma once

#include "bit_reader.hpp"
#include "parse_common.hpp"
#include "syntax_model.hpp"

#include <cstdint>

namespace hevc_guard::detail {

struct RpsParseOptions {
    /// Index of this RPS: i in SPS array, or numSpsRps for a slice-inline RPS.
    std::uint32_t stRpsIdx = 0;
    /// sps_num_short_term_ref_pic_sets (the SPS array length).
    std::uint32_t numSpsRps = 0;
    /// True when invoked from a slice segment header (adds delta_idx_minus1).
    bool sliceInline = false;
    /// DPB buffer cap = sps_max_dec_pic_buffering_minus1[maxSub]+1.
    std::uint64_t dpbCap = 16;
    /// SPS state to record per-set counts (nullptr for slice-inline parsing).
    SpsInfo* sps = nullptr;
};

/// Parse one st_ref_pic_set() structure and audit cross indices / counts.
/// Returns false after reporting a fatal parse error.
bool parseStRefPicSet(BitReader& reader, ParseContext& ctx,
                      const RpsParseOptions& options);

}  // namespace hevc_guard::detail
