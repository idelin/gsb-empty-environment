// SPDX-License-Identifier: MIT
//
// tensor_reorder: embeddable C++20 pure-standard-library multidimensional
// tensor memory reordering engine.
//
// The library performs an arbitrary axis permutation of a strided source
// tensor and writes a compact row-major (C-contiguous) destination.  The
// element coordinate mapping is exactly the naive nested-loop copy:
//
//   For every output coordinate c[0..ndim):
//       out_offset = c[0]*U[0] + ... + c[ndim-1]*U[ndim-1]
//       in_offset  = c[0]*src.stride[perm[0]] + ...
//                    + c[ndim-1]*src.stride[perm[ndim-1]]
//       dst[out_offset] = src.data[in_offset]
//
// where perm[k] is the SOURCE axis supplying output axis k.  Strides are in
// ELEMENTS (not bytes) and may be zero (broadcast) or negative (reverse).

#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace tensor_reorder {

inline constexpr int kMaxDims = 8;

/// Hard cap on temporary working memory per permute() call (2 MiB).  The
/// engine only reserves cache-resident tile staging buffers; the total across
/// worker threads never exceeds this bound.
inline constexpr std::size_t kMaxScratchBytes = 2u * 1024u * 1024u;

enum class dtype : std::uint8_t {
  float32 = 0,
  int16 = 1,
  int8 = 2,
};

[[nodiscard]] constexpr std::size_t dtype_element_size(dtype dt) noexcept {
  switch (dt) {
    case dtype::float32: return 4;
    case dtype::int16: return 2;
    case dtype::int8: return 1;
  }
  return 0;
}

/// Descriptor of a (possibly non-contiguous) source tensor view.  Strides are
/// signed element strides; `data` addresses coordinate (0,...,0), so negative
/// strides place elements below the base pointer.
struct tensor_view {
  dtype dtype = dtype::float32;
  int ndim = 0;
  std::int64_t shape[kMaxDims] = {};
  std::int64_t stride[kMaxDims] = {};
  const void* data = nullptr;
};

enum class status_code : std::uint8_t {
  ok = 0,
  invalid_dtype,
  invalid_ndim,
  invalid_shape,
  invalid_stride,
  invalid_permutation,
  null_data,
  overlapping_buffers,
  overflow,
  bad_workspace,
  out_of_memory,
  internal_error,
};

struct status {
  status_code code = status_code::ok;
  const char* message = "";

  [[nodiscard]] constexpr bool ok() const noexcept {
    return code == status_code::ok;
  }
  explicit operator bool() const noexcept { return ok(); }
};

[[nodiscard]] const char* status_message(status_code code) noexcept;

/// Optional caller-owned scratch.  When ptr is null the library allocates its
/// own capped staging buffer(s); otherwise it fits tile geometry to `bytes`
/// and performs no allocation.
struct workspace {
  void* ptr = nullptr;
  std::size_t bytes = 0;
};

struct permute_config {
  /// Max worker threads; 0 = auto (hardware concurrency, serial for small
  /// jobs).  Set 1 for the deterministic single-thread kernel.
  int max_threads = 0;
  /// Scratch cap for the internal allocator; clamped to kMaxScratchBytes.
  std::size_t scratch_cap = kMaxScratchBytes;
};

struct permute_stats {
  std::uint64_t elements = 0;
  std::size_t scratch_bytes = 0;
  int threads_used = 1;
};

/// Permute `src` by `perm` (perm[k] = source axis for output axis k) into the
/// compact contiguous buffer `dst`.  Validates everything and checks src/dst
/// aliasing before touching memory; noexcept and allocation-failure safe.
[[nodiscard]] status permute(const tensor_view& src, const int* perm,
                             void* dst) noexcept;

/// Full entry point with workspace, configuration and statistics.
[[nodiscard]] status permute_ex(const tensor_view& src, const int* perm,
                                void* dst, workspace ws = {},
                                const permute_config& cfg = {},
                                permute_stats* stats = nullptr) noexcept;

/// Typed convenience wrapper for float / int16_t / int8_t element tensors.
template <class T>
[[nodiscard]] status permute_typed(const T* src, const std::int64_t* shape,
                                   const std::int64_t* stride, int ndim,
                                   const int* perm, T* dst,
                                   const permute_config& cfg = {},
                                   permute_stats* stats = nullptr) noexcept {
  tensor_view view{};
  if constexpr (std::is_same_v<T, float>) {
    view.dtype = dtype::float32;
  } else if constexpr (std::is_same_v<T, std::int16_t>) {
    view.dtype = dtype::int16;
  } else if constexpr (std::is_same_v<T, std::int8_t> ||
                       std::is_same_v<T, signed char>) {
    view.dtype = dtype::int8;
  } else {
    return status{status_code::invalid_dtype,
                 "permute_typed: unsupported T (use float, int16_t or int8_t)"};
  }
  view.ndim = ndim;
  for (int i = 0; i < ndim && i < kMaxDims; ++i) {
    view.shape[i] = shape[i];
    view.stride[i] = stride[i];
  }
  view.data = static_cast<const void*>(src);
  return permute_ex(view, perm, static_cast<void*>(dst), workspace{}, cfg, stats);
}

}  // namespace tensor_reorder
