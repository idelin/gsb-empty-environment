// SPDX-License-Identifier: MIT
//
// API contract tests: argument validation, error codes, and src/dst alias
// overlap detection (including negative-stride spans and nested buffers).

#include "test_helpers.hpp"

#include <cstdint>
#include <vector>

using namespace trtest;
using tensor_reorder::dtype;
using tensor_reorder::status_code;
using tensor_reorder::tensor_view;

namespace {

tensor_view make_basic_view(std::vector<float>& buf) {
  tensor_view v{};
  v.dtype = dtype::float32;
  v.ndim = 2;
  v.shape[0] = 32;
  v.shape[1] = 32;
  v.stride[0] = 32;
  v.stride[1] = 1;
  v.data = buf.data();
  return v;
}

void test_validation() {
  std::vector<float> buf(4096, 1.0f);
  std::vector<float> out(1024, 0.0f);
  const int perm[2] = {1, 0};

  // Invalid dtype.
  {
    tensor_view v = make_basic_view(buf);
    v.dtype = static_cast<dtype>(99);
    TR_CHECK_EQ(tensor_reorder::permute(v, perm, out.data()).code,
               status_code::invalid_dtype);
  }
  // Invalid rank (0 and 9).
  {
    tensor_view v = make_basic_view(buf);
    v.ndim = 0;
    TR_CHECK_EQ(tensor_reorder::permute(v, perm, out.data()).code,
               status_code::invalid_ndim);
    v.ndim = 9;
    TR_CHECK_EQ(tensor_reorder::permute(v, perm, out.data()).code,
               status_code::invalid_ndim);
  }
  // Negative shape.
  {
    tensor_view v = make_basic_view(buf);
    v.shape[0] = -1;
    TR_CHECK_EQ(tensor_reorder::permute(v, perm, out.data()).code,
               status_code::invalid_shape);
  }
  // Null permutation.
  TR_CHECK_EQ(tensor_reorder::permute(make_basic_view(buf), nullptr,
                                     out.data())
                  .code,
              status_code::invalid_permutation);
  // Permutation out of range.
  {
    const int bad[2] = {0, 2};
    TR_CHECK_EQ(tensor_reorder::permute(make_basic_view(buf), bad, out.data())
                    .code,
                status_code::invalid_permutation);
  }
  // Duplicate / missing axis.
  {
    const int dup[2] = {0, 0};
    TR_CHECK_EQ(tensor_reorder::permute(make_basic_view(buf), dup, out.data())
                    .code,
                status_code::invalid_permutation);
    const int missing[2] = {1, 1};
    TR_CHECK_EQ(tensor_reorder::permute(make_basic_view(buf), missing,
                                         out.data())
                    .code,
                status_code::invalid_permutation);
  }
  // Null data / null destination for a non-empty tensor.
  {
    tensor_view v = make_basic_view(buf);
    v.data = nullptr;
    TR_CHECK_EQ(tensor_reorder::permute(v, perm, out.data()).code,
               status_code::null_data);
    TR_CHECK_EQ(tensor_reorder::permute(make_basic_view(buf), perm, nullptr)
                    .code,
                status_code::null_data);
  }
  // ndim 1 is accepted as a trivial permutation (spec targets 2..8).
  {
    tensor_view v{};
    v.dtype = dtype::int8;
    v.ndim = 1;
    v.shape[0] = 16;
    v.stride[0] = 1;
    v.data = buf.data();
    std::vector<int8_t> one_out(16);
    const int p1[1] = {0};
    TR_CHECK(tensor_reorder::permute(v, p1, one_out.data()).ok());
  }
}

void test_overlap() {
  // Same buffer as src and dst -> overlap error, and buffer untouched by the
  // rejected call (validation precedes copying).
  {
    std::vector<float> buf(1024);
    for (std::size_t i = 0; i < buf.size(); ++i) buf[i] = static_cast<float>(i);
    const float before_first = buf[0];
    tensor_view v = make_basic_view(buf);  // 32x32 contiguous
    const int perm[2] = {1, 0};
    tensor_reorder::status st = tensor_reorder::permute(v, perm, buf.data());
    TR_CHECK_EQ(st.code, status_code::overlapping_buffers);
    TR_CHECK(buf[0] == before_first);
  }
  // Destination inside the source span.
  {
    std::vector<float> buf(4096);
    tensor_view v = make_basic_view(buf);  // src span = first 1024 floats
    const int perm[2] = {1, 0};
    TR_CHECK_EQ(tensor_reorder::permute(v, perm, buf.data() + 16).code,
               status_code::overlapping_buffers);
    TR_CHECK_EQ(tensor_reorder::permute(v, perm, buf.data() + 1000).code,
               status_code::overlapping_buffers);
  }
  // Distinct, non-overlapping buffers -> success.
  {
    std::vector<float> src(1024, 2.0f);
    std::vector<float> dst(1024, 0.0f);
    tensor_view v = make_basic_view(src);
    v.data = src.data();
    const int perm[2] = {1, 0};
    TR_CHECK(tensor_reorder::permute(v, perm, dst.data()).ok());
    for (float x : dst) TR_CHECK(x == 2.0f);
  }
  // Negative-stride source span extends below base; a dst placed in that
  // backing region must still be detected.
  {
    std::vector<float> backing(64);
    tensor_view v{};
    v.dtype = dtype::float32;
    v.ndim = 2;
    v.shape[0] = 32;
    v.shape[1] = 2;
    v.stride[0] = -2;  // rows walk backward by 2 elements
    v.stride[1] = 1;
    v.data = backing.data() + 62;  // coord (0,0) near the high end
    const int perm[2] = {0, 1};
    // The accessed span covers roughly backing[0..63]; placing dst at the
    // start of backing aliases it.
    TR_CHECK_EQ(
        tensor_reorder::permute(v, perm, backing.data()).code,
        status_code::overlapping_buffers);
  }
  // Two disjoint allocations where the strided source has a large sparse span
  // but the dense dst is a separate vector -> no false alias.
  {
    std::vector<float> big(1 << 20);
    std::vector<float> dst(1024);
    tensor_view v{};
    v.dtype = dtype::float32;
    v.ndim = 2;
    v.shape[0] = 32;
    v.shape[1] = 32;
    v.stride[0] = 1024;  // large gaps
    v.stride[1] = 1;
    v.data = big.data();
    const int perm[2] = {1, 0};
    TR_CHECK(tensor_reorder::permute(v, perm, dst.data()).ok());
  }
}

void test_status_strings() {
  TR_CHECK(std::string(tensor_reorder::status_message(
                           status_code::overlapping_buffers))
               .find("overlap") != std::string::npos);
  TR_CHECK(tensor_reorder::status_message(status_code::ok) != nullptr);
}

}  // namespace

int main() {
  std::printf("== API validation ==\n");
  test_validation();
  std::printf("== overlap / aliasing ==\n");
  test_overlap();
  std::printf("== status strings ==\n");
  test_status_strings();
  std::printf("\napi tests: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
