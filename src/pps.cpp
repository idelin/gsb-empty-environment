#include "pps.hpp"

#include "scaling_list.hpp"

#include <string>

namespace hevc_guard::detail {

bool parsePps(const std::uint8_t* rbsp, std::size_t size,
             ParseContext& ctx, const SpsTable& spsTable, PpsInfo& info) {
    BitReader reader(rbsp, size);
    ctx.location = "PPS";

    std::uint32_t ppsId = 0;
    std::uint32_t spsId = 0;
    if (!readUeField(reader, ctx, "pps_pic_parameter_set_id", ppsId) ||
        !readUeField(reader, ctx, "pps_seq_parameter_set_id", spsId)) {
        return false;
    }
    info.ppsIdDecoded = true;
    info.ppsId = ppsId;
    info.spsId = spsId;
    ctx.location = "PPS[pps_id=" + std::to_string(ppsId) + "]";

    if (ppsId > 63) {
        ctx.report(FindingCode::InvalidPpsId,
                   "pps_pic_parameter_set_id=" + std::to_string(ppsId) +
                       " is outside the allowed range 0..63");
    }

    const auto spsIt = spsTable.find(spsId);
    if (spsIt == spsTable.end()) {
        ctx.report(FindingCode::DanglingSpsReference,
                   "PPS pps_id=" + std::to_string(ppsId) +
                       " references pps_seq_parameter_set_id=" +
                       std::to_string(spsId) +
                       ", but no activated SPS with that id was found");
        return false;
    }
    const SpsInfo& sps = spsIt->second;

    bool dependentSliceSegmentsEnabledFlag = false;
    bool outputFlagPresentFlag = false;
    std::uint64_t numExtraSliceHeaderBits = 0;
    bool signDataHidingEnabledFlag = false;
    bool cabacInitPresentFlag = false;
    std::uint32_t numRefIdxL0DefaultActiveMinus1 = 0;
    std::uint32_t numRefIdxL1DefaultActiveMinus1 = 0;
    std::int32_t initQpMinus26 = 0;
    bool constrainedIntraPredFlag = false;
    bool transformSkipEnabledFlag = false;
    bool cuQpDeltaEnabledFlag = false;

    if (!readFlagField(reader, ctx,
                       "dependent_slice_segments_enabled_flag",
                       dependentSliceSegmentsEnabledFlag) ||
        !readFlagField(reader, ctx, "output_flag_present_flag",
                       outputFlagPresentFlag) ||
        !readBitsField(reader, 3, ctx, "num_extra_slice_header_bits",
                       numExtraSliceHeaderBits) ||
        !readFlagField(reader, ctx, "sign_data_hiding_enabled_flag",
                       signDataHidingEnabledFlag) ||
        !readFlagField(reader, ctx, "cabac_init_present_flag",
                       cabacInitPresentFlag) ||
        !readUeField(reader, ctx,
                    "num_ref_idx_l0_default_active_minus1",
                    numRefIdxL0DefaultActiveMinus1) ||
        !readUeField(reader, ctx,
                    "num_ref_idx_l1_default_active_minus1",
                    numRefIdxL1DefaultActiveMinus1) ||
        !readSeField(reader, ctx, "init_qp_minus26", initQpMinus26) ||
        !readFlagField(reader, ctx, "constrained_intra_pred_flag",
                       constrainedIntraPredFlag) ||
        !readFlagField(reader, ctx, "transform_skip_enabled_flag",
                       transformSkipEnabledFlag) ||
        !readFlagField(reader, ctx, "cu_qp_delta_enabled_flag",
                       cuQpDeltaEnabledFlag)) {
        return false;
    }

    info.dependentSliceSegmentsEnabled =
        dependentSliceSegmentsEnabledFlag;
    info.outputFlagPresent = outputFlagPresentFlag;
    info.numExtraSliceHeaderBits =
        static_cast<std::uint32_t>(numExtraSliceHeaderBits);
    info.initQpMinus26 = initQpMinus26;

    // HEVC QP_Y = 26 + init_qp_minus26 with QP_Y in 0..51.
    if (initQpMinus26 < -26 || initQpMinus26 > 25) {
        ctx.report(FindingCode::InvalidInitQp,
                   "init_qp_minus26=" + std::to_string(initQpMinus26) +
                       " is outside the valid range [-26, 25] (derived QP_Y=" +
                       std::to_string(26 + initQpMinus26) + ")");
    }

    if (cuQpDeltaEnabledFlag) {
        std::uint32_t diffCuQpDeltaDepth = 0;
        if (!readUeField(reader, ctx, "diff_cu_qp_delta_depth",
                         diffCuQpDeltaDepth)) {
            return false;
        }
    }

    std::int32_t ppsCbQpOffset = 0;
    std::int32_t ppsCrQpOffset = 0;
    bool sliceChromaQpOffsetsPresentFlag = false;
    bool weightedPredFlag = false;
    bool weightedBipredFlag = false;
    bool transquantBypassEnabledFlag = false;
    bool tilesEnabledFlag = false;
    bool entropyCodingSyncEnabledFlag = false;
    if (!readSeField(reader, ctx, "pps_cb_qp_offset", ppsCbQpOffset) ||
        !readSeField(reader, ctx, "pps_cr_qp_offset", ppsCrQpOffset) ||
        !readFlagField(reader, ctx,
                       "pps_slice_chroma_qp_offsets_present_flag",
                       sliceChromaQpOffsetsPresentFlag) ||
        !readFlagField(reader, ctx, "weighted_pred_flag",
                       weightedPredFlag) ||
        !readFlagField(reader, ctx, "weighted_bipred_flag",
                       weightedBipredFlag) ||
        !readFlagField(reader, ctx, "transquant_bypass_enabled_flag",
                       transquantBypassEnabledFlag) ||
        !readFlagField(reader, ctx, "tiles_enabled_flag",
                       tilesEnabledFlag) ||
        !readFlagField(reader, ctx, "entropy_coding_sync_enabled_flag",
                       entropyCodingSyncEnabledFlag)) {
        return false;
    }

    info.tilesEnabled = tilesEnabledFlag;
    if (tilesEnabledFlag) {
        std::uint32_t numTileColumnsMinus1 = 0;
        std::uint32_t numTileRowsMinus1 = 0;
        if (!readUeField(reader, ctx, "num_tile_columns_minus1",
                         numTileColumnsMinus1) ||
            !readUeField(reader, ctx, "num_tile_rows_minus1",
                         numTileRowsMinus1)) {
            return false;
        }
        const std::uint32_t numTileColumns = numTileColumnsMinus1 + 1;
        const std::uint32_t numTileRows = numTileRowsMinus1 + 1;
        info.numTileColumns = numTileColumns;
        info.numTileRows = numTileRows;

        const std::uint32_t pictureWidthCtbs = sps.picWidthInCtbs;
        const std::uint32_t pictureHeightCtbs = sps.picHeightInCtbs;

        // Every tile is at least one CTB wide/tall, so the tile count itself
        // must not exceed the picture CTB grid. This also bounds the loops
        // below against attacker-controlled ue counts.
        if (pictureWidthCtbs == 0 || pictureHeightCtbs == 0 ||
            numTileColumns > pictureWidthCtbs ||
            numTileRows > pictureHeightCtbs) {
            ctx.report(
                FindingCode::TileGridOverflow,
                "tile grid " + std::to_string(numTileColumns) + " columns x " +
                    std::to_string(numTileRows) + " rows exceeds the picture "
                    "CTB grid " +
                    std::to_string(pictureWidthCtbs) + " x " +
                    std::to_string(pictureHeightCtbs) +
                    " (from SPS sps_id=" + std::to_string(spsId) + ")");
            return false;
        }

        bool uniformSpacingFlag = false;
        if (!readFlagField(reader, ctx, "uniform_spacing_flag",
                           uniformSpacingFlag)) {
            return false;
        }

        if (!uniformSpacingFlag) {
            std::uint64_t columnWidthSumCtbs = 0;
            for (std::uint32_t column = 0; column < numTileColumns;
                 ++column) {
                std::uint32_t columnWidthMinus1 = 0;
                if (!readUeField(reader, ctx, "column_width_minus1",
                                 columnWidthMinus1)) {
                    return false;
                }
                columnWidthSumCtbs +=
                    static_cast<std::uint64_t>(columnWidthMinus1) + 1;
                if (columnWidthSumCtbs > pictureWidthCtbs) {
                    ctx.report(
                        FindingCode::TileGridOverflow,
                        "sum of explicit tile column widths (" +
                            std::to_string(columnWidthSumCtbs) +
                            " CTBs after column " +
                            std::to_string(column) + ") exceeds picture width " +
                            std::to_string(pictureWidthCtbs) +
                            " CTBs; column_width_minus1=" +
                            std::to_string(columnWidthMinus1));
                    return false;
                }
            }

            std::uint64_t rowHeightSumCtbs = 0;
            for (std::uint32_t row = 0; row < numTileRows; ++row) {
                std::uint32_t rowHeightMinus1 = 0;
                if (!readUeField(reader, ctx, "row_height_minus1",
                                 rowHeightMinus1)) {
                    return false;
                }
                rowHeightSumCtbs +=
                    static_cast<std::uint64_t>(rowHeightMinus1) + 1;
                if (rowHeightSumCtbs > pictureHeightCtbs) {
                    ctx.report(
                        FindingCode::TileGridOverflow,
                        "sum of explicit tile row heights (" +
                            std::to_string(rowHeightSumCtbs) +
                            " CTBs after row " + std::to_string(row) +
                            ") exceeds picture height " +
                            std::to_string(pictureHeightCtbs) +
                            " CTBs; row_height_minus1=" +
                            std::to_string(rowHeightMinus1));
                    return false;
                }
            }
        }

        bool loopFilterAcrossTilesEnabledFlag = false;
        if (!readFlagField(reader, ctx,
                           "loop_filter_across_tiles_enabled_flag",
                           loopFilterAcrossTilesEnabledFlag)) {
            return false;
        }
    }

    bool loopFilterAcrossSlicesEnabledFlag = false;
    bool deblockingFilterControlPresentFlag = false;
    if (!readFlagField(reader, ctx,
                       "loop_filter_across_slices_enabled_flag",
                       loopFilterAcrossSlicesEnabledFlag) ||
        !readFlagField(reader, ctx,
                       "deblocking_filter_control_present_flag",
                       deblockingFilterControlPresentFlag)) {
        return false;
    }
    if (deblockingFilterControlPresentFlag) {
        bool deblockingFilterOverrideEnabledFlag = false;
        bool ppsDeblockingFilterDisabledFlag = false;
        if (!readFlagField(reader, ctx,
                           "deblocking_filter_override_enabled_flag",
                           deblockingFilterOverrideEnabledFlag) ||
            !readFlagField(reader, ctx,
                           "pps_deblocking_filter_disabled_flag",
                           ppsDeblockingFilterDisabledFlag)) {
            return false;
        }
        if (!ppsDeblockingFilterDisabledFlag) {
            std::int32_t betaOffsetDiv2 = 0;
            std::int32_t tcOffsetDiv2 = 0;
            if (!readSeField(reader, ctx, "pps_beta_offset_div2",
                             betaOffsetDiv2) ||
                !readSeField(reader, ctx, "pps_tc_offset_div2",
                             tcOffsetDiv2)) {
                return false;
            }
        }
    }

    bool ppsScalingListDataPresentFlag = false;
    if (!readFlagField(reader, ctx, "pps_scaling_list_data_present_flag",
                       ppsScalingListDataPresentFlag)) {
        return false;
    }
    if (ppsScalingListDataPresentFlag) {
        ctx.location = "PPS[pps_id=" + std::to_string(ppsId) +
                       "]/scaling_list_data";
        if (!parseScalingListData(reader, ctx)) {
            return false;
        }
    }

    bool listsModificationPresentFlag = false;
    std::uint32_t log2ParallelMergeLevelMinus2 = 0;
    bool sliceSegmentHeaderExtensionPresentFlag = false;
    bool ppsExtensionPresentFlag = false;
    if (!readFlagField(reader, ctx, "lists_modification_present_flag",
                       listsModificationPresentFlag) ||
        !readUeField(reader, ctx, "log2_parallel_merge_level_minus2",
                    log2ParallelMergeLevelMinus2) ||
        !readFlagField(reader, ctx,
                       "slice_segment_header_extension_present_flag",
                       sliceSegmentHeaderExtensionPresentFlag) ||
        !readFlagField(reader, ctx, "pps_extension_present_flag",
                       ppsExtensionPresentFlag)) {
        return false;
    }

    ctx.location = "PPS[pps_id=" + std::to_string(ppsId) + "]";
    return true;
}

}  // namespace hevc_guard::detail
