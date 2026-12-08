// SPDX-License-Identifier: MIT
// Internal shared declarations for the tensor_reorder implementation.

#pragma once

#include "tensor_reorder/tensor_reorder.hpp"

#include <cstdint>
#include <cstddef>

namespace tensor_reorder::detail {

using i64 = std::int64_t;
using u64 = std::uint64_t;
using byte = std::byte;

#if defined(__SIZEOF_INT128__)
using i128 = __int128_t;
#define TR_HAS_I128 1
#else
using i128 = long long;
#endif

/// One axis of the planned output-order mapping.  All offsets are in ELEMENTS.
struct Axis {
  i64 len = 0;          // output extent == src.shape[perm[k]]
  i64 dst_stride = 1;   // canonical contiguous output stride (> 0)
  i64 src_stride = 0;   // signed source element stride src.stride[perm[k]]
};

struct Plan {
  dtype dt = dtype::float32;
  std::size_t elem_bytes = 4;
  int ndim = 0;
  const void* src_base = nullptr;
  void* dst_base = nullptr;
  Axis axis[tensor_reorder::kMaxDims]{};
  i64 total_elems = 0;          // N = product of output extents
  std::size_t total_bytes = 0;  // N * elem_bytes
  i64 src_off_min = 0;          // min source element offset vs src_base
  i64 src_off_max = 0;          // max source element offset vs src_base
  bool buffers_overlap = false; // conservative byte-span alias detection
};

/// Validate the public descriptor/permutation, compute the output mapping and
/// the alias analysis.  Returns a non-ok status before any copy is performed.
[[nodiscard]] status build_plan(const tensor_view& src, const int* perm,
                                void* dst, Plan& plan) noexcept;

/// Dispatch to the dtype-specialized blocked kernel.
[[nodiscard]] status execute_plan(const Plan& plan,
                                  const permute_config& cfg,
                                  workspace ws,
                                  permute_stats* stats) noexcept;

}  // namespace tensor_reorder::detail
