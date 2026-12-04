#include "sps.hpp"

#include "scaling_list.hpp"
#include "st_ref_pic_set.hpp"

#include <algorithm>
#include <string>
#include <vector>

namespace hevc_guard::detail {

namespace {

// Walk profile_tier_level() so the reader stays aligned with the SPS syntax
// up to sps_seq_parameter_set_id. Only fields needed for alignment are read;
// reserved bits are skipped.
bool parseProfileTierLevel(BitReader& reader, ParseContext& ctx,
                           bool profilePresentFlag,
                           std::uint32_t maxSubLayersMinus1) {
    if (profilePresentFlag) {
        std::uint64_t profileSpace = 0;
        std::uint64_t tierFlag = 0;
        std::uint64_t profileIdc = 0;
        if (!readBitsField(reader, 2, ctx, "general_profile_space",
                           profileSpace) ||
            !readBitsField(reader, 1, ctx, "general_tier_flag", tierFlag) ||
            !readBitsField(reader, 3, ctx, "general_profile_idc",
                           profileIdc)) {
            return false;
        }
        for (unsigned j = 0; j < 32; ++j) {
            bool compatibilityFlag = false;
            if (!readFlagField(reader, ctx,
                               "general_profile_compatibility_flag",
                               compatibilityFlag)) {
                return false;
            }
        }
        const char* const constraintFlags[] = {
            "general_progressive_source_flag",
            "general_interlaced_source_flag",
            "general_non_packed_constraint_flag",
            "general_frame_only_constraint_flag",
        };
        for (const char* field : constraintFlags) {
            bool flagValue = false;
            if (!readFlagField(reader, ctx, field, flagValue)) {
                return false;
            }
        }
        if (!skipBitsField(reader, 44, ctx,
                           "general_reserved_zero_44bits")) {
            return false;
        }
    }

    std::uint64_t levelIdc = 0;
    if (!readBitsField(reader, 8, ctx, "general_level_idc", levelIdc)) {
        return false;
    }

    std::vector<bool> subLayerProfilePresent(maxSubLayersMinus1 + 1, false);
    std::vector<bool> subLayerLevelPresent(maxSubLayersMinus1 + 1, false);
    for (std::uint32_t i = 0; i <= maxSubLayersMinus1; ++i) {
        bool profilePresent = false;
        bool levelPresent = false;
        if (!readFlagField(reader, ctx, "sub_layer_profile_present_flag",
                           profilePresent) ||
            !readFlagField(reader, ctx, "sub_layer_level_present_flag",
                           levelPresent)) {
            return false;
        }
        subLayerProfilePresent[i] = profilePresent;
        subLayerLevelPresent[i] = levelPresent;
    }

    if (maxSubLayersMinus1 > 0) {
        for (std::uint32_t i = maxSubLayersMinus1 + 1; i < 8; ++i) {
            if (!skipBitsField(reader, 2, ctx, "reserved_zero_2bits")) {
                return false;
            }
        }
    }

    for (std::uint32_t i = 0; i <= maxSubLayersMinus1; ++i) {
        if (subLayerProfilePresent[i]) {
            std::uint64_t unused = 0;
            if (!readBitsField(reader, 2, ctx, "sub_layer_profile_space",
                               unused) ||
                !readBitsField(reader, 1, ctx, "sub_layer_tier_flag",
                               unused) ||
                !readBitsField(reader, 3, ctx, "sub_layer_profile_idc",
                               unused)) {
                return false;
            }
            for (unsigned j = 0; j < 32; ++j) {
                bool flagValue = false;
                if (!readFlagField(reader, ctx,
                                   "sub_layer_profile_compatibility_flag",
                                   flagValue)) {
                    return false;
                }
            }
            for (unsigned k = 0; k < 4; ++k) {
                bool flagValue = false;
                if (!readFlagField(reader, ctx,
                                  "sub_layer_constraint_flag", flagValue)) {
                    return false;
                }
            }
            if (!skipBitsField(reader, 44, ctx,
                               "sub_layer_reserved_zero_44bits")) {
                return false;
            }
        }
        if (subLayerLevelPresent[i]) {
            std::uint64_t subLevelIdc = 0;
            if (!readBitsField(reader, 8, ctx, "sub_layer_level_idc",
                               subLevelIdc)) {
                return false;
            }
        }
    }
    return true;
}

}  // namespace

bool parseSps(const std::uint8_t* rbsp, std::size_t size,
             ParseContext& ctx, SpsInfo& info) {
    BitReader reader(rbsp, size);
    ctx.location = "SPS";

    std::uint64_t maxSubLayers64 = 0;
    if (!readBitsField(reader, 3, ctx, "sps_max_sub_layers_minus1",
                       maxSubLayers64)) {
        return false;
    }
    const std::uint32_t maxSubLayersMinus1 =
        static_cast<std::uint32_t>(maxSubLayers64);
    info.maxSubLayersMinus1 = maxSubLayersMinus1;
    if (maxSubLayersMinus1 > 6) {
        ctx.report(FindingCode::InvalidMaxSubLayersMinus1,
                   "sps_max_sub_layers_minus1=" +
                       std::to_string(maxSubLayersMinus1) +
                       " is outside the allowed range 0..6");
    }

    bool temporalIdNesting = false;
    if (!readFlagField(reader, ctx, "sps_temporal_id_nesting_flag",
                       temporalIdNesting)) {
        return false;
    }

    if (!parseProfileTierLevel(reader, ctx, true, maxSubLayersMinus1)) {
        return false;
    }

    std::uint32_t spsId = 0;
    if (!readUeField(reader, ctx, "sps_seq_parameter_set_id", spsId)) {
        return false;
    }
    info.spsIdDecoded = true;
    info.spsId = spsId;
    ctx.location = "SPS[sps_id=" + std::to_string(spsId) + "]";
    if (spsId > 15) {
        ctx.report(FindingCode::InvalidSpsId,
                   "sps_seq_parameter_set_id=" + std::to_string(spsId) +
                       " is outside the allowed range 0..15");
    }

    std::uint32_t chromaFormatIdc = 0;
    if (!readUeField(reader, ctx, "chroma_format_idc", chromaFormatIdc)) {
        return false;
    }
    info.chromaFormatIdc = chromaFormatIdc;
    if (chromaFormatIdc > 3) {
        ctx.report(FindingCode::InvalidChromaFormatIdc,
                   "chroma_format_idc=" + std::to_string(chromaFormatIdc) +
                       " is outside the allowed range 0..3");
    }
    if (chromaFormatIdc == 3) {
        bool separateColourPlaneFlag = false;
        if (!readFlagField(reader, ctx, "separate_colour_plane_flag",
                           separateColourPlaneFlag)) {
            return false;
        }
    }

    std::uint32_t picWidth = 0;
    std::uint32_t picHeight = 0;
    if (!readUeField(reader, ctx, "sps_pic_width_in_luma_samples",
                     picWidth) ||
        !readUeField(reader, ctx, "sps_pic_height_in_luma_samples",
                     picHeight)) {
        return false;
    }
    info.width = picWidth;
    info.height = picHeight;
    if (picWidth == 0) {
        ctx.report(FindingCode::InvalidPictureWidth,
                   "sps_pic_width_in_luma_samples must be non-zero");
    }
    if (picHeight == 0) {
        ctx.report(FindingCode::InvalidPictureHeight,
                   "sps_pic_height_in_luma_samples must be non-zero");
    }

    bool conformanceWindowFlag = false;
    if (!readFlagField(reader, ctx, "sps_conformance_window_flag",
                       conformanceWindowFlag)) {
        return false;
    }
    if (conformanceWindowFlag) {
        const char* offsets[] = {
            "sps_conf_win_left_offset", "sps_conf_win_right_offset",
            "sps_conf_win_top_offset",  "sps_conf_win_bottom_offset"};
        for (const char* field : offsets) {
            std::uint32_t offset = 0;
            if (!readUeField(reader, ctx, field, offset)) {
                return false;
            }
        }
    }

    std::uint32_t bitDepthLumaMinus8 = 0;
    std::uint32_t bitDepthChromaMinus8 = 0;
    if (!readUeField(reader, ctx, "sps_bit_depth_luma_minus8",
                     bitDepthLumaMinus8) ||
        !readUeField(reader, ctx, "sps_bit_depth_chroma_minus8",
                     bitDepthChromaMinus8)) {
        return false;
    }
    info.bitDepthLumaMinus8 = bitDepthLumaMinus8;
    if (bitDepthLumaMinus8 > 8) {
        ctx.report(FindingCode::InvalidBitDepth,
                   "sps_bit_depth_luma_minus8=" +
                       std::to_string(bitDepthLumaMinus8) +
                       " exceeds the maximum 8 (bit depth must be 8..16)");
    }
    if (bitDepthChromaMinus8 > 8) {
        ctx.report(FindingCode::InvalidBitDepth,
                   "sps_bit_depth_chroma_minus8=" +
                       std::to_string(bitDepthChromaMinus8) +
                       " exceeds the maximum 8 (bit depth must be 8..16)");
    }

    std::uint32_t log2MaxPocLsbMinus4 = 0;
    if (!readUeField(reader, ctx,
                     "sps_log2_max_pic_order_cnt_lsb_minus4",
                     log2MaxPocLsbMinus4)) {
        return false;
    }
    info.log2MaxPocLsbMinus4 = log2MaxPocLsbMinus4;
    if (log2MaxPocLsbMinus4 > 28) {
        ctx.report(FindingCode::MalformedSps,
                   "sps_log2_max_pic_order_cnt_lsb_minus4=" +
                       std::to_string(log2MaxPocLsbMinus4) +
                       " yields a POC LSB width above 32 bits");
    }

    bool subLayerOrderingInfoPresent = false;
    if (!readFlagField(reader, ctx,
                       "sps_sub_layer_ordering_info_present_flag",
                       subLayerOrderingInfoPresent)) {
        return false;
    }
    const std::uint32_t orderingStart =
        subLayerOrderingInfoPresent ? 0u : maxSubLayersMinus1;
    std::uint32_t maxDecPicBufferingMinus1 = 0;
    for (std::uint32_t i = orderingStart; i <= maxSubLayersMinus1; ++i) {
        std::uint32_t decBufferingMinus1 = 0;
        std::uint32_t maxNumReorderPics = 0;
        std::uint32_t maxLatencyIncreasePlus1 = 0;
        if (!readUeField(reader, ctx,
                         "sps_max_dec_pic_buffering_minus1",
                         decBufferingMinus1) ||
            !readUeField(reader, ctx, "sps_max_num_reorder_pics",
                        maxNumReorderPics) ||
            !readUeField(reader, ctx,
                        "sps_max_latency_increase_plus1",
                        maxLatencyIncreasePlus1)) {
            return false;
        }
        maxDecPicBufferingMinus1 = decBufferingMinus1;
    }
    info.maxDecPicBuffering =
        static_cast<std::uint64_t>(maxDecPicBufferingMinus1) + 1;

    std::uint32_t log2MinCodingBlockSizeMinus3 = 0;
    std::uint32_t log2DiffMaxMinCodingBlockSize = 0;
    if (!readUeField(reader, ctx,
                    "sps_log2_min_luma_coding_block_size_minus3",
                    log2MinCodingBlockSizeMinus3) ||
        !readUeField(reader, ctx,
                    "sps_log2_diff_max_min_luma_coding_block_size",
                    log2DiffMaxMinCodingBlockSize)) {
        return false;
    }
    const std::uint64_t minCbLog2SizeY =
        3ULL + log2MinCodingBlockSizeMinus3;
    const std::uint64_t ctbLog2SizeY =
        minCbLog2SizeY + log2DiffMaxMinCodingBlockSize;
    if (minCbLog2SizeY > 30 || ctbLog2SizeY > 30) {
        ctx.report(FindingCode::InvalidCodingBlockSize,
                    "coding block log2 sizes out of safe range: MinCbLog2=" +
                        std::to_string(minCbLog2SizeY) + ", CtbLog2=" +
                        std::to_string(ctbLog2SizeY));
    } else {
        info.minCbLog2SizeY = static_cast<std::uint32_t>(minCbLog2SizeY);
        info.ctbLog2SizeY = static_cast<std::uint32_t>(ctbLog2SizeY);
        info.minCbSizeY = 1ULL << minCbLog2SizeY;
        info.ctbSizeY = 1ULL << ctbLog2SizeY;

        if (picWidth != 0 &&
            static_cast<std::uint64_t>(picWidth) % info.minCbSizeY != 0) {
            ctx.report(FindingCode::InvalidPictureDimensions,
                        "sps_pic_width_in_luma_samples=" +
                            std::to_string(picWidth) +
                            " is not a multiple of MinCbSizeY=" +
                            std::to_string(info.minCbSizeY));
        }
        if (picHeight != 0 &&
            static_cast<std::uint64_t>(picHeight) % info.minCbSizeY != 0) {
            ctx.report(FindingCode::InvalidPictureDimensions,
                        "sps_pic_height_in_luma_samples=" +
                            std::to_string(picHeight) +
                            " is not a multiple of MinCbSizeY=" +
                            std::to_string(info.minCbSizeY));
        }

        info.picWidthInCtbs = static_cast<std::uint32_t>(
            (static_cast<std::uint64_t>(picWidth) + info.ctbSizeY - 1) /
            info.ctbSizeY);
        info.picHeightInCtbs = static_cast<std::uint32_t>(
            (static_cast<std::uint64_t>(picHeight) + info.ctbSizeY - 1) /
            info.ctbSizeY);
        info.picSizeInCtbs =
            static_cast<std::uint64_t>(info.picWidthInCtbs) *
            info.picHeightInCtbs;
    }

    std::uint32_t log2MinTransformBlockSizeMinus2 = 0;
    std::uint32_t log2DiffMaxMinTransformBlockSize = 0;
    std::uint32_t maxTransformHierarchyDepthInter = 0;
    std::uint32_t maxTransformHierarchyDepthIntra = 0;
    if (!readUeField(reader, ctx,
                     "sps_log2_min_luma_transform_block_size_minus2",
                     log2MinTransformBlockSizeMinus2) ||
        !readUeField(reader, ctx,
                     "sps_log2_diff_max_min_luma_transform_block_size",
                     log2DiffMaxMinTransformBlockSize) ||
        !readUeField(reader, ctx,
                     "sps_max_transform_hierarchy_depth_inter",
                     maxTransformHierarchyDepthInter) ||
        !readUeField(reader, ctx,
                     "sps_max_transform_hierarchy_depth_intra",
                     maxTransformHierarchyDepthIntra)) {
        return false;
    }

    bool scalingListEnabledFlag = false;
    if (!readFlagField(reader, ctx, "sps_scaling_list_enabled_flag",
                       scalingListEnabledFlag)) {
        return false;
    }
    if (scalingListEnabledFlag) {
        bool scalingListDataPresentFlag = false;
        if (!readFlagField(reader, ctx,
                           "sps_scaling_list_data_present_flag",
                           scalingListDataPresentFlag)) {
            return false;
        }
        if (scalingListDataPresentFlag) {
            ctx.location = "SPS[sps_id=" + std::to_string(spsId) +
                           "]/scaling_list_data";
            if (!parseScalingListData(reader, ctx)) {
                return false;
            }
        }
    }

    bool ampEnabledFlag = false;
    bool sampleAdaptiveOffsetEnabledFlag = false;
    bool pcmEnabledFlag = false;
    if (!readFlagField(reader, ctx, "sps_amp_enabled_flag",
                       ampEnabledFlag) ||
        !readFlagField(reader, ctx,
                       "sps_sample_adaptive_offset_enabled_flag",
                       sampleAdaptiveOffsetEnabledFlag) ||
        !readFlagField(reader, ctx, "sps_pcm_enabled_flag",
                       pcmEnabledFlag)) {
        return false;
    }
    if (pcmEnabledFlag) {
        std::uint64_t pcmBitDepthLumaMinus1 = 0;
        std::uint64_t pcmBitDepthChromaMinus1 = 0;
        std::uint32_t pcmLog2MinCodingBlockSizeMinus3 = 0;
        std::uint32_t pcmLog2DiffMaxMinCodingBlockSize = 0;
        bool pcmLoopFilterDisabledFlag = false;
        if (!readBitsField(reader, 4, ctx,
                           "pcm_sample_bit_depth_luma_minus1",
                           pcmBitDepthLumaMinus1) ||
            !readBitsField(reader, 4, ctx,
                           "pcm_sample_bit_depth_chroma_minus1",
                           pcmBitDepthChromaMinus1) ||
            !readUeField(reader, ctx,
                        "pcm_log2_min_pcm_luma_coding_block_size_minus3",
                        pcmLog2MinCodingBlockSizeMinus3) ||
            !readUeField(reader, ctx,
                        "pcm_log2_diff_max_min_pcm_luma_coding_block_size",
                        pcmLog2DiffMaxMinCodingBlockSize) ||
            !readFlagField(reader, ctx, "pcm_loop_filter_disabled_flag",
                           pcmLoopFilterDisabledFlag)) {
            return false;
        }
    }

    std::uint32_t numShortTermRefPicSets = 0;
    if (!readUeField(reader, ctx,
                     "sps_num_short_term_ref_pic_sets",
                     numShortTermRefPicSets)) {
        return false;
    }
    info.numShortTermRefPicSets = numShortTermRefPicSets;
    ctx.location = "SPS[sps_id=" + std::to_string(spsId) +
                   "]/st_ref_pic_sets";
    if (numShortTermRefPicSets > 64) {
        ctx.report(FindingCode::TooManyShortTermRefPicSets,
                   "sps_num_short_term_ref_pic_sets=" +
                       std::to_string(numShortTermRefPicSets) +
                       " exceeds the hard limit 64");
        return false;
    }

    info.rpsNumNegative.assign(numShortTermRefPicSets, 0);
    info.rpsNumPositive.assign(numShortTermRefPicSets, 0);
    for (std::uint32_t rpsIndex = 0; rpsIndex < numShortTermRefPicSets;
         ++rpsIndex) {
        ctx.location = "SPS[sps_id=" + std::to_string(spsId) +
                       "]/st_ref_pic_set[" + std::to_string(rpsIndex) + "]";
        const RpsParseOptions options{
            rpsIndex,
            numShortTermRefPicSets,
            /*sliceInline=*/false,
            info.maxDecPicBuffering,
            &info,
        };
        if (!parseStRefPicSet(reader, ctx, options)) {
            return false;
        }
    }

    ctx.location = "SPS[sps_id=" + std::to_string(spsId) + "]";
    return true;
}

}  // namespace hevc_guard::detail
