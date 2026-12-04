#include "st_ref_pic_set.hpp"

namespace hevc_guard::detail {

bool parseStRefPicSet(BitReader& reader, ParseContext& ctx,
                      const RpsParseOptions& options) {
    const std::uint32_t idx = options.stRpsIdx;
    const std::uint32_t numSpsRps = options.numSpsRps;

    // inter_ref_pic_set_prediction_flag is present for every RPS except the
    // very first SPS set (stRpsIdx == 0). A slice-inline RPS with zero SPS
    // sets also has stRpsIdx == 0 and therefore no flag.
    bool interPrediction = false;
    if (idx != 0) {
        if (!readFlagField(reader, ctx,
                           "inter_ref_pic_set_prediction_flag",
                           interPrediction)) {
            return false;
        }
    }

    if (interPrediction) {
        std::uint32_t deltaIdxMinus1 = 0;
        std::uint32_t refRpsIndex = 0;

        // The delta index only exists for a slice-header inline RPS, where
        // stRpsIdx equals the SPS array length.
        if (idx == numSpsRps) {
            if (!readUeField(reader, ctx, "delta_idx_minus1",
                             deltaIdxMinus1)) {
                return false;
            }
            if (numSpsRps == 0 || deltaIdxMinus1 >= numSpsRps) {
                ctx.report(
                    FindingCode::InvalidRefRpsIndex,
                    "slice inline st_ref_pic_set delta_idx_minus1=" +
                        std::to_string(deltaIdxMinus1) +
                        " references SPS st_ref_pic_set index " +
                        std::to_string(static_cast<std::int64_t>(numSpsRps) -
                                       1 -
                                       static_cast<std::int64_t>(deltaIdxMinus1)) +
                        ", but the SPS defines only " +
                        std::to_string(numSpsRps) + " set(s)");
                return false;
            }
            refRpsIndex = numSpsRps - 1 - deltaIdxMinus1;
        } else {
            // SPS RPS i is predicted from the immediately preceding set i-1.
            refRpsIndex = idx - 1;
        }

        bool deltaRpsSign = false;
        if (!readFlagField(reader, ctx, "delta_rps_sign", deltaRpsSign)) {
            return false;
        }
        std::uint32_t absDeltaRpsMinus1 = 0;
        if (!readUeField(reader, ctx, "abs_delta_rps_minus1",
                         absDeltaRpsMinus1)) {
            return false;
        }

        // The flag loop runs over NumDeltaPocs of the referenced RPS.
        std::uint64_t numDeltaPocs = 0;
        if (options.sps != nullptr &&
            refRpsIndex < options.sps->rpsNumNegative.size() &&
            refRpsIndex < options.sps->rpsNumPositive.size()) {
            numDeltaPocs = static_cast<std::uint64_t>(
                               options.sps->rpsNumNegative[refRpsIndex]) +
                           options.sps->rpsNumPositive[refRpsIndex];
        }
        for (std::uint64_t j = 0; j <= numDeltaPocs; ++j) {
            bool usedByCurrPic = false;
            if (!readFlagField(reader, ctx,
                               "used_by_curr_pic_flag", usedByCurrPic)) {
                return false;
            }
            if (!usedByCurrPic) {
                bool useDeltaFlag = false;
                if (!readFlagField(reader, ctx, "use_delta_flag",
                                   useDeltaFlag)) {
                    return false;
                }
            }
        }
        return true;
    }

    std::uint32_t numNegativePics = 0;
    std::uint32_t numPositivePics = 0;
    if (!readUeField(reader, ctx, "num_negative_pics", numNegativePics)) {
        return false;
    }
    if (!readUeField(reader, ctx, "num_positive_pics", numPositivePics)) {
        return false;
    }

    const std::uint64_t referenceCount =
        static_cast<std::uint64_t>(numNegativePics) + numPositivePics;
    if (referenceCount > options.dpbCap) {
        ctx.report(
            FindingCode::RefPicSetCountExceedsDpb,
            "st_ref_pic_set declares " + std::to_string(numNegativePics) +
                " negative + " + std::to_string(numPositivePics) +
                " positive reference pictures (" +
                std::to_string(referenceCount) +
                "), exceeding the SPS DPB buffer cap " +
                std::to_string(options.dpbCap) +
                " (sps_max_dec_pic_buffering_minus1+1)");
        return false;
    }

    if (options.sps != nullptr && !options.sliceInline) {
        if (options.sps->rpsNumNegative.size() <= idx) {
            options.sps->rpsNumNegative.resize(idx + 1, 0);
            options.sps->rpsNumPositive.resize(idx + 1, 0);
        }
        options.sps->rpsNumNegative[idx] = numNegativePics;
        options.sps->rpsNumPositive[idx] = numPositivePics;
    }

    for (std::uint32_t i = 0; i < numNegativePics; ++i) {
        std::uint32_t deltaPocMinus1 = 0;
        if (!readUeField(reader, ctx, "delta_poc_s0_minus1",
                         deltaPocMinus1)) {
            return false;
        }
        bool usedByCurrPic = false;
        if (!readFlagField(reader, ctx, "used_by_curr_pic_s0_flag",
                           usedByCurrPic)) {
            return false;
        }
    }
    for (std::uint32_t i = 0; i < numPositivePics; ++i) {
        std::uint32_t deltaPocMinus1 = 0;
        if (!readUeField(reader, ctx, "delta_poc_s1_minus1",
                         deltaPocMinus1)) {
            return false;
        }
        bool usedByCurrPic = false;
        if (!readFlagField(reader, ctx, "used_by_curr_pic_s1_flag",
                           usedByCurrPic)) {
            return false;
        }
    }
    return true;
}

}  // namespace hevc_guard::detail
