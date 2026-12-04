#pragma once

#include <cstdint>
#include <map>
#include <vector>

namespace hevc_guard::detail {

/// Decoded SPS state required by PPS / slice cross-reference checks.
struct SpsInfo {
    bool spsIdDecoded = false;
    std::uint32_t spsId = 0;
    std::uint32_t maxSubLayersMinus1 = 0;
    std::uint32_t chromaFormatIdc = 1;

    std::uint32_t width = 0;
    std::uint32_t height = 0;

    std::uint32_t minCbLog2SizeY = 3;
    std::uint32_t ctbLog2SizeY = 6;
    std::uint64_t minCbSizeY = 8;
    std::uint64_t ctbSizeY = 64;

    std::uint32_t picWidthInCtbs = 0;
    std::uint32_t picHeightInCtbs = 0;
    std::uint64_t picSizeInCtbs = 0;

    std::uint32_t bitDepthLumaMinus8 = 0;
    std::uint32_t log2MaxPocLsbMinus4 = 0;

    /// sps_max_dec_pic_buffering_minus1[maxSubLayers] + 1 (DPB cap).
    std::uint64_t maxDecPicBuffering = 16;

    std::uint32_t numShortTermRefPicSets = 0;
    /// Per SPS st_ref_pic_set: number of negative / positive pictures.
    std::vector<std::uint32_t> rpsNumNegative;
    std::vector<std::uint32_t> rpsNumPositive;

    std::size_t naluIndex = 0;
};

/// Decoded PPS state required by slice header checks.
struct PpsInfo {
    bool ppsIdDecoded = false;
    std::uint32_t ppsId = 0;
    std::uint32_t spsId = 0;

    bool dependentSliceSegmentsEnabled = false;
    bool outputFlagPresent = false;
    std::uint32_t numExtraSliceHeaderBits = 0;

    bool tilesEnabled = false;
    std::uint32_t numTileColumns = 1;
    std::uint32_t numTileRows = 1;

    std::int32_t initQpMinus26 = 0;

    std::size_t naluIndex = 0;
};

/// Decoded slice header state used for reporting / cross checks.
struct SliceInfo {
    bool firstSliceSegmentInPic = true;
    std::uint32_t ppsId = 0;
    std::uint32_t sliceType = 0;
    bool hasSliceSegmentAddress = false;
    std::uint32_t sliceSegmentAddress = 0;
    bool hasRefRpsIdx = false;
    std::uint32_t refRpsIdx = 0;
    std::size_t naluIndex = 0;
};

using SpsTable = std::map<std::uint32_t, SpsInfo>;
using PpsTable = std::map<std::uint32_t, PpsInfo>;

}  // namespace hevc_guard::detail
