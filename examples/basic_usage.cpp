// SPDX-License-Identifier: MIT
//
// Minimal embeddable usage example: transpose a non-contiguous float32 view
// into a compact contiguous output and verify against the naive mapping.

#include "tensor_reorder/naive_reference.hpp"
#include "tensor_reorder/tensor_reorder.hpp"

#include <cstdint>
#include <cstdio>
#include <vector>

int main() {
  // Source is a 3x4 matrix stored row-major with an extra gap: row stride 8
  // elements instead of the compact 4 (a large-stride slice of a bigger buf).
  constexpr int rows = 3;
  constexpr int cols = 4;
  constexpr std::int64_t row_stride = 8;
  std::vector<float> backing(static_cast<std::size_t>(rows - 1) * row_stride +
                             cols);
  for (int r = 0; r < rows; ++r) {
    for (int c = 0; c < cols; ++c) {
      backing[static_cast<std::size_t>(r) * row_stride + c] =
          static_cast<float>(r * cols + c + 1);
    }
  }

  tensor_reorder::tensor_view src{};
  src.dtype = tensor_reorder::dtype::float32;
  src.ndim = 2;
  src.shape[0] = rows;
  src.shape[1] = cols;
  src.stride[0] = row_stride;
  src.stride[1] = 1;
  src.data = backing.data();

  const int perm[2] = {1, 0};  // transpose -> 4x3 contiguous
  std::vector<float> dst(static_cast<std::size_t>(rows) * cols, 0.0f);

  tensor_reorder::permute_stats stats{};
  tensor_reorder::status st =
      tensor_reorder::permute_ex(src, perm, dst.data(), {}, {}, &stats);
  if (!st.ok()) {
    std::printf("permute failed: %s\n", st.message);
    return 1;
  }

  std::vector<float> expected(dst.size());
  const std::int64_t shape[2] = {rows, cols};
  const std::int64_t stride[2] = {row_stride, 1};
  tensor_reorder::naive_permute<float>(backing.data(), shape, stride, 2, perm,
                                      expected.data());

  bool ok = dst == expected;
  std::printf("transpose %dx%d (row stride %lld) -> %dx%d\n", rows, cols,
              static_cast<long long>(row_stride), cols, rows);
  for (int c = 0; c < cols; ++c) {
    std::printf("  ");
    for (int r = 0; r < rows; ++r) {
      std::printf("%5.0f ", dst[static_cast<std::size_t>(c) * rows + r]);
    }
    std::printf("\n");
  }
  std::printf("elements=%llu threads=%d scratch=%zu bytes, naive-match=%s\n",
              static_cast<unsigned long long>(stats.elements),
              stats.threads_used, stats.scratch_bytes, ok ? "yes" : "no");
  return ok ? 0 : 1;
}
