// SPDX-License-Identifier: MIT

#include "tensor_reorder/tensor_reorder_c.h"

#include <cstdint>
#include <cstring>
#include <cstdio>
#include <vector>

namespace {
int failures = 0;
int checks = 0;

void check(bool cond, const char* what) {
  ++checks;
  if (!cond) {
    ++failures;
    std::printf("C ABI check failed: %s\n", what);
  }
}
}  // namespace

int main() {
  check(tr_version() == 10000, "version");
  check(std::strcmp(tr_status_string(TR_OK), "ok") == 0, "status string");

  // int16 2x3 transpose through the C ABI.
  {
    std::int16_t src[6] = {1, 2, 3, 4, 5, 6};
    std::int16_t dst[6] = {0};
    tr_tensor_t t{};
    t.dtype = TR_I16;
    t.ndim = 2;
    t.shape[0] = 2;
    t.shape[1] = 3;
    t.stride[0] = 3;
    t.stride[1] = 1;
    t.data = src;
    const int perm[2] = {1, 0};
    tr_status_t st = tr_permute(&t, perm, dst);
    check(st == TR_OK, "tr_permute ok");
    const std::int16_t want[6] = {1, 4, 2, 5, 3, 6};
    check(std::memcmp(dst, want, sizeof(want)) == 0, "transpose values");
  }

  // int8 with a zero-stride broadcast.
  {
    std::int8_t row[3] = {7, 8, 9};
    std::int8_t dst[6] = {0};
    tr_tensor_t t{};
    t.dtype = TR_I8;
    t.ndim = 2;
    t.shape[0] = 2;
    t.shape[1] = 3;
    t.stride[0] = 0;
    t.stride[1] = 1;
    t.data = row;
    const int perm[2] = {1, 0};
    check(tr_permute(&t, perm, dst) == TR_OK, "broadcast ok");
    const std::int8_t want[6] = {7, 7, 8, 8, 9, 9};
    check(std::memcmp(dst, want, sizeof(want)) == 0, "broadcast values");
  }

  // Overlap through C ABI.
  {
    float buf[1024];
    tr_tensor_t t{};
    t.dtype = TR_F32;
    t.ndim = 2;
    t.shape[0] = 32;
    t.shape[1] = 32;
    t.stride[0] = 32;
    t.stride[1] = 1;
    t.data = buf;
    const int perm[2] = {1, 0};
    check(tr_permute(&t, perm, buf) == TR_OVERLAPPING_BUFFERS, "overlap error");
    check(tr_permute(nullptr, perm, buf) == TR_INVALID_DTYPE, "null tensor");
  }

  std::printf("c abi tests: %d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
