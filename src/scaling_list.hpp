#pragma once

#include "bit_reader.hpp"
#include "parse_common.hpp"

namespace hevc_guard::detail {

/// Parse HEVC scaling_list_data() and audit:
///  - scaling_list_pred_matrix_id_delta back-reference stays inside the
///    current sizeId matrix group (refMatrixId = matrixId - delta >= 0);
///  - every signed scaling_list_delta_coef / dc coefficient is in [-128, 127].
/// Returns false after reporting a fatal-for-this-NALU parse error.
bool parseScalingListData(BitReader& reader, ParseContext& ctx);

}  // namespace hevc_guard::detail
