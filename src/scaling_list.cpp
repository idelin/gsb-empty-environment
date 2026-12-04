#include "scaling_list.hpp"

namespace hevc_guard::detail {

bool parseScalingListData(BitReader& reader, ParseContext& ctx) {
    const std::string savedLocation = ctx.location;

    for (std::uint32_t sizeId = 0; sizeId < 4; ++sizeId) {
        // sizeId == 3 (32x32) only carries matrixId 0..2.
        const std::uint32_t matrixCount = (sizeId == 3) ? 3u : 6u;
        for (std::uint32_t matrixId = 0; matrixId < matrixCount; ++matrixId) {
            ctx.location = "scaling_list_data[sizeId=" +
                           std::to_string(sizeId) + ",matrixId=" +
                           std::to_string(matrixId) + "]";

            bool predModeFlag = false;
            if (!readFlagField(reader, ctx, "scaling_list_pred_mode_flag",
                               predModeFlag)) {
                ctx.location = savedLocation;
                return false;
            }

            if (!predModeFlag) {
                // Explicit prediction from an earlier matrix of the same size:
                // refMatrixId = matrixId - scaling_list_pred_matrix_id_delta.
                // The delta must not back-track before matrix 0.
                std::uint32_t delta = 0;
                if (!readUeField(reader, ctx,
                                "scaling_list_pred_matrix_id_delta", delta)) {
                    ctx.location = savedLocation;
                    return false;
                }
                if (delta > matrixId) {
                    ctx.report(
                        FindingCode::ScalingListMatrixIndexOutOfRange,
                        "scaling_list_pred_matrix_id_delta=" +
                            std::to_string(delta) + " at matrixId=" +
                            std::to_string(matrixId) +
                            " back-tracks to matrix index " +
                            std::to_string(static_cast<std::int64_t>(matrixId) -
                                           static_cast<std::int64_t>(delta)) +
                            ", which is outside [0," +
                            std::to_string(matrixId) + "]");
                    ctx.location = savedLocation;
                    return false;
                }
                continue;
            }

            if (sizeId >= 2) {
                std::int32_t dcCoefMinus8 = 0;
                if (!readSeField(reader, ctx,
                                 "scaling_list_dc_coef_minus8",
                                 dcCoefMinus8)) {
                    ctx.location = savedLocation;
                    return false;
                }
                if (dcCoefMinus8 < -128 || dcCoefMinus8 > 127) {
                    ctx.report(FindingCode::ScalingListCoefficientOutOfRange,
                               "scaling_list_dc_coef_minus8=" +
                                   std::to_string(dcCoefMinus8) +
                                   " is outside the signed byte range [-128,127]");
                    ctx.location = savedLocation;
                    return false;
                }
            }

            // 4x4 lists have 16 entries; all other sizes have 64.
            const std::uint32_t coefCount = (sizeId == 0) ? 16u : 64u;
            for (std::uint32_t i = 0; i < coefCount; ++i) {
                std::int32_t deltaCoef = 0;
                if (!readSeField(reader, ctx, "scaling_list_delta_coef",
                                 deltaCoef)) {
                    ctx.location = savedLocation;
                    return false;
                }
                if (deltaCoef < -128 || deltaCoef > 127) {
                    ctx.report(
                        FindingCode::ScalingListCoefficientOutOfRange,
                        "scaling_list_delta_coef[" + std::to_string(i) +
                            "]=" + std::to_string(deltaCoef) +
                            " is outside the signed byte range [-128,127]");
                    ctx.location = savedLocation;
                    return false;
                }
            }
        }
    }

    ctx.location = savedLocation;
    return true;
}

}  // namespace hevc_guard::detail
