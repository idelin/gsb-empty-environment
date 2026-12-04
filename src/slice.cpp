#include "slice.hpp"

#include "st_ref_pic_set.hpp"

#include <string>

namespace hevc_guard::detail {

bool parseSliceHeader(const std::uint8_t* rbsp, std::size_t size,
                     ParseContext& ctx, std::uint8_t nalUnitType,
                     const SpsTable& spsTable, const PpsTable& ppsTable,
                     SliceInfo& info) {
    BitReader reader(rbsp, size);
    ctx.location = "SliceHeader(nal_unit_type=" +
                    std::to_string(static_cast<unsigned>(nalUnitType)) + ")";

    bool firstSliceSegmentInPicFlag = false;
    if (!readFlagField(reader, ctx, "first_slice_segment_in_pic_flag",
                       firstSliceSegmentInPicFlag)) {
        return false;
    }
    info.firstSliceSegmentInPic = firstSliceSegmentInPicFlag;

    // IRAP NAL units (BLA 16..18, IDR 19..20, CRA 21, reserved 22..23) carry
    // no_output_of_prior_pics_flag right after the first-slice flag.
    if (nalUnitType >= 16 && nalUnitType <= 23) {
        bool noOutputOfPriorPicsFlag = false;
        if (!readFlagField(reader, ctx, "no_output_of_prior_pics_flag",
                           noOutputOfPriorPicsFlag)) {
            return false;
        }
    }

    std::uint32_t ppsId = 0;
    if (!readUeField(reader, ctx, "slice_pic_parameter_set_id", ppsId)) {
        return false;
    }
    info.ppsId = ppsId;
    ctx.location = "SliceHeader[pps_id=" + std::to_string(ppsId) + "]";

    const auto ppsIt = ppsTable.find(ppsId);
    if (ppsIt == ppsTable.end()) {
        ctx.report(FindingCode::DanglingPpsReference,
                   "slice header references slice_pic_parameter_set_id=" +
                       std::to_string(ppsId) +
                       ", but no active PPS with that id exists in the stream");
        return false;
    }
    const PpsInfo& pps = ppsIt->second;

    const auto spsIt = spsTable.find(pps.spsId);
    const SpsInfo* sps = (spsIt == spsTable.end()) ? nullptr : &spsIt->second;
    if (sps == nullptr) {
        ctx.report(FindingCode::DanglingSpsReference,
                   "PPS pps_id=" + std::to_string(pps.ppsId) +
                       " references missing SPS sps_id=" +
                       std::to_string(pps.spsId) +
                       " while parsing slice header");
        return false;
    }

    bool dependentSliceSegmentFlag = false;
    if (!firstSliceSegmentInPicFlag) {
        if (pps.dependentSliceSegmentsEnabled) {
            if (!readFlagField(reader, ctx, "dependent_slice_segment_flag",
                               dependentSliceSegmentFlag)) {
                return false;
            }
        }

        std::uint32_t sliceSegmentAddress = 0;
        if (!readUeField(reader, ctx, "slice_segment_address",
                         sliceSegmentAddress)) {
            return false;
        }
        info.hasSliceSegmentAddress = true;
        info.sliceSegmentAddress = sliceSegmentAddress;

        // slice_segment_address is a raster CTB index in [0, PicSizeInCtbsY).
        if (sps->picSizeInCtbs == 0 ||
            static_cast<std::uint64_t>(sliceSegmentAddress) >=
                sps->picSizeInCtbs) {
            ctx.report(
                FindingCode::SliceAddressOutOfRange,
                "slice_segment_address=" + std::to_string(sliceSegmentAddress) +
                    " is outside the CTU grid of " +
                    std::to_string(sps->picWidthInCtbs) + " x " +
                    std::to_string(sps->picHeightInCtbs) + " = " +
                    std::to_string(sps->picSizeInCtbs) +
                    " CTUs (SPS sps_id=" + std::to_string(sps->spsId) + ")");
            return false;
        }
    }

    // The remainder of the slice header is skipped for dependent slices.
    if (!dependentSliceSegmentFlag) {
        for (std::uint32_t i = 0; i < pps.numExtraSliceHeaderBits; ++i) {
            bool reservedFlag = false;
            if (!readFlagField(reader, ctx, "slice_reserved_flag",
                               reservedFlag)) {
                return false;
            }
        }

        std::uint32_t sliceType = 0;
        if (!readUeField(reader, ctx, "slice_type", sliceType)) {
            return false;
        }
        info.sliceType = sliceType;

        if (pps.outputFlagPresent) {
            bool picOutputFlag = false;
            if (!readFlagField(reader, ctx, "pic_output_flag",
                               picOutputFlag)) {
                return false;
            }
        }

        if (sps->chromaFormatIdc == 3) {
            std::uint64_t colourPlaneId = 0;
            if (!readBitsField(reader, 2, ctx, "colour_plane_id",
                               colourPlaneId)) {
                return false;
            }
        }

        // IDR slices (19 IDR_W_RADL, 20 IDR_N_LP) have no POC / RPS block.
        if (nalUnitType != 19 && nalUnitType != 20) {
            const unsigned pocLsbBits =
                4u + sps->log2MaxPocLsbMinus4;
            if (pocLsbBits > 64) {
                ctx.report(FindingCode::MalformedSliceHeader,
                           "log2_max_pic_order_cnt_lsb_minus4=" +
                               std::to_string(sps->log2MaxPocLsbMinus4) +
                               " makes the POC LSB field too wide to read");
                return false;
            }
            std::uint64_t slicePicOrderCntLsb = 0;
            if (!readBitsField(reader, pocLsbBits, ctx,
                               "slice_pic_order_cnt_lsb",
                               slicePicOrderCntLsb)) {
                return false;
            }

            bool shortTermRefPicSetSpsFlag = false;
            if (!readFlagField(reader, ctx,
                               "short_term_ref_pic_set_sps_flag",
                               shortTermRefPicSetSpsFlag)) {
                return false;
            }

            if (!shortTermRefPicSetSpsFlag) {
                // Inline RPS: stRpsIdx equals the number of SPS RPS sets.
                ctx.location =
                    "SliceHeader[pps_id=" + std::to_string(ppsId) +
                    "]/inline st_ref_pic_set";
                const RpsParseOptions options{
                    sps->numShortTermRefPicSets,
                    sps->numShortTermRefPicSets,
                    /*sliceInline=*/true,
                    sps->maxDecPicBuffering,
                    /*sps=*/nullptr,
                };
                if (!parseStRefPicSet(reader, ctx, options)) {
                    return false;
                }
            } else {
                if (sps->numShortTermRefPicSets == 0) {
                    ctx.report(
                        FindingCode::InvalidRefRpsIndex,
                        "short_term_ref_pic_set_sps_flag=1 but the active SPS "
                        "defines zero short-term reference picture sets");
                    return false;
                }
                std::uint32_t shortTermRefPicSetIdx = 0;
                if (!readUeField(reader, ctx,
                                 "short_term_ref_pic_set_idx",
                                 shortTermRefPicSetIdx)) {
                    return false;
                }
                info.hasRefRpsIdx = true;
                info.refRpsIdx = shortTermRefPicSetIdx;
                if (shortTermRefPicSetIdx >= sps->numShortTermRefPicSets) {
                    ctx.report(
                        FindingCode::InvalidRefRpsIndex,
                        "short_term_ref_pic_set_idx=" +
                            std::to_string(shortTermRefPicSetIdx) +
                            " is outside the SPS st_ref_pic_set range "
                            "[0," +
                            std::to_string(sps->numShortTermRefPicSets - 1) +
                            "]");
                    return false;
                }
            }
        }
    }

    ctx.location = "SliceHeader[pps_id=" + std::to_string(ppsId) + "]";
    return true;
}

}  // namespace hevc_guard::detail
