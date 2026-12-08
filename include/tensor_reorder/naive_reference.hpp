// SPDX-License-Identifier: MIT
//
// Canonical naive nested-loop reference implementation.  This is the exact
// "朴素嵌套循环拷贝" semantics the optimized engine must match bit-for-bit.
// It is intentionally simple and scalar so benchmark speedups are measured
// against the straightforward implementation described in the task.

#pragma once

#include <cstdint>

#include "tensor_reorder.hpp"

namespace tensor_reorder {
namespace detail_naive {

template <class T>
inline void naive_recurse(const T* __restrict__ src, T* __restrict__ dst,
                          int ndim, int axis,
                          const std::int64_t* out_shape,
                          const std::int64_t* src_out_stride,
                          const std::int64_t* dst_out_stride,
                          std::int64_t src_offset,
                          std::int64_t dst_offset) {
  if (axis == ndim) {
    dst[dst_offset] = src[src_offset];
    return;
  }
  const std::int64_t extent = out_shape[axis];
  const std::int64_t ss = src_out_stride[axis];
  const std::int64_t ds = dst_out_stride[axis];
  for (std::int64_t coord = 0; coord < extent; ++coord) {
    naive_recurse(src, dst, ndim, axis + 1, out_shape, src_out_stride,
                  dst_out_stride, src_offset + coord * ss,
                  dst_offset + coord * ds);
  }
}

}  // namespace detail_naive

/// Naive nested-loop permutation.
///
/// `src_stride[i]` is the source element stride of source axis `i`; `perm[k]`
/// is the source axis corresponding to output axis `k`.  `out_shape[k]` must
/// equal `shape[perm[k]]`.  `dst` is compact C-contiguous storage.  Works for
/// zero strides (broadcast) and negative strides (reverse views) because all
/// address arithmetic is signed and coordinate-exact.
template <class T>
inline void naive_permute(const T* src, const std::int64_t* shape,
                          const std::int64_t* src_stride, int ndim,
                          const int* perm, T* dst) {
  std::int64_t out_shape[kMaxDims] = {};
  std::int64_t src_out_stride[kMaxDims] = {};
  std::int64_t dst_out_stride[kMaxDims] = {};

  for (int k = 0; k < ndim; ++k) {
    out_shape[k] = shape[perm[k]];
    src_out_stride[k] = src_stride[perm[k]];
  }
  dst_out_stride[ndim - 1] = 1;
  for (int k = ndim - 2; k >= 0; --k) {
    dst_out_stride[k] = dst_out_stride[k + 1] * out_shape[k + 1];
  }

  detail_naive::naive_recurse<T>(src, dst, ndim, 0, out_shape,
                                 src_out_stride, dst_out_stride, 0, 0);
}

}  // namespace tensor_reorder
