// SPDX-License-Identifier: MIT

#include "internal.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>

namespace tensor_reorder {

const char* status_message(status_code code) noexcept {
  switch (code) {
    case status_code::ok: return "ok";
    case status_code::invalid_dtype: return "unsupported dtype (expected float32/int16/int8)";
    case status_code::invalid_ndim: return "ndim must be in [1, 8]";
    case status_code::invalid_shape: return "shape dimensions must be non-negative";
    case status_code::invalid_stride: return "stride is out of range";
    case status_code::invalid_permutation: return "perm must be a permutation of [0, ndim)";
    case status_code::null_data: return "non-empty tensor requires non-null data and dst";
    case status_code::overlapping_buffers: return "source and destination memory ranges overlap";
    case status_code::overflow: return "tensor size or offset overflows supported range";
    case status_code::bad_workspace: return "caller workspace is too small or invalid";
    case status_code::out_of_memory: return "failed to allocate bounded scratch memory";
    case status_code::internal_error: return "internal error";
  }
  return "unknown status";
}

namespace detail {

namespace {

constexpr i128 kAddrLimit = (i128{1} << 62);

status fail(status_code code) noexcept {
  return status{code, status_message(code)};
}

}  // namespace

status build_plan(const tensor_view& src, const int* perm, void* dst,
                  Plan& plan) noexcept {
  plan = Plan{};
  plan.dt = src.dtype;
  plan.elem_bytes = dtype_element_size(src.dtype);
  if (plan.elem_bytes == 0) {
    return fail(status_code::invalid_dtype);
  }

  if (src.ndim < 1 || src.ndim > kMaxDims) {
    return fail(status_code::invalid_ndim);
  }
  plan.ndim = src.ndim;

  for (int i = 0; i < src.ndim; ++i) {
    if (src.shape[i] < 0) {
      return fail(status_code::invalid_shape);
    }
  }

  if (perm == nullptr) {
    return fail(status_code::invalid_permutation);
  }
  bool seen[kMaxDims] = {};
  for (int k = 0; k < src.ndim; ++k) {
    const int axis = perm[k];
    if (axis < 0 || axis >= src.ndim || seen[axis]) {
      return fail(status_code::invalid_permutation);
    }
    seen[axis] = true;
  }

  // Output extents and canonical contiguous destination strides.
  i64 out_shape[kMaxDims];
  i128 total = 1;
  for (int k = 0; k < src.ndim; ++k) {
    out_shape[k] = src.shape[perm[k]];
    total *= static_cast<i128>(out_shape[k]);
    if (total > (i128{1} << 62)) {
      return fail(status_code::overflow);
    }
  }
  if (total > static_cast<i128>(std::numeric_limits<std::size_t>::max()) /
                   static_cast<i128>(plan.elem_bytes)) {
    return fail(status_code::overflow);
  }
  plan.total_elems = static_cast<i64>(total);
  plan.total_bytes = static_cast<std::size_t>(total) * plan.elem_bytes;

  // Zero-length dimension: the result is empty; no pointers or copies needed.
  if (plan.total_elems == 0) {
    plan.src_base = src.data;
    plan.dst_base = dst;
    return status{status_code::ok, status_message(status_code::ok)};
  }

  if (src.data == nullptr || dst == nullptr) {
    return fail(status_code::null_data);
  }
  plan.src_base = src.data;
  plan.dst_base = dst;

  plan.axis[src.ndim - 1].dst_stride = 1;
  for (int k = src.ndim - 2; k >= 0; --k) {
    plan.axis[k].dst_stride =
        plan.axis[k + 1].dst_stride * out_shape[k + 1];
  }

  i128 off_min = 0;
  i128 off_max = 0;
  for (int k = 0; k < src.ndim; ++k) {
    const int source_axis = perm[k];
    const i64 extent = out_shape[k];
    const i64 s = src.stride[source_axis];
    Axis& ax = plan.axis[k];
    ax.len = extent;
    ax.src_stride = s;
    // ax.dst_stride was filled by the canonical stride loop above.

    const i128 last = static_cast<i128>(extent - 1) * static_cast<i128>(s);
    off_min += std::min<i128>(0, last);
    off_max += std::max<i128>(0, last);
  }

  if (off_min < -kAddrLimit || off_max > kAddrLimit) {
    return fail(status_code::invalid_stride);
  }
  plan.src_off_min = static_cast<i64>(off_min);
  plan.src_off_max = static_cast<i64>(off_max);

  // Conservative alias analysis: the destination is a dense byte interval of
  // total_bytes; the source's accessed coordinates are contained in the byte
  // span [base + es*off_min, base + es*off_max + es).  Half-open interval
  // intersection never misses a true alias, including negative strides and
  // zero-stride broadcast views.
  const auto src_addr = reinterpret_cast<std::uintptr_t>(src.data);
  const auto dst_addr = reinterpret_cast<std::uintptr_t>(dst);
  const i128 src_lo =
      static_cast<i128>(src_addr) +
      static_cast<i128>(plan.elem_bytes) * static_cast<i128>(plan.src_off_min);
  const i128 src_hi =
      static_cast<i128>(src_addr) +
      static_cast<i128>(plan.elem_bytes) * static_cast<i128>(plan.src_off_max) +
      static_cast<i128>(plan.elem_bytes);
  const i128 dst_lo = static_cast<i128>(dst_addr);
  const i128 dst_hi =
      dst_lo + static_cast<i128>(plan.total_bytes);
  plan.buffers_overlap = (std::max(src_lo, dst_lo) < std::min(src_hi, dst_hi));

  return status{status_code::ok, status_message(status_code::ok)};
}

}  // namespace detail
}  // namespace tensor_reorder
