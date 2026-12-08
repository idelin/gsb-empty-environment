// SPDX-License-Identifier: MIT
//
// Correctness suite: hand-computed golden mappings, exhaustive permutations
// for small ranks, and randomized differential testing against the naive
// nested-loop reference across all dtypes, ranks 2..8 and stride classes.

#include "test_helpers.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <numeric>
#include <random>
#include <vector>

using namespace trtest;
using i64 = std::int64_t;

namespace {

void run_golden_cases() {
  // 2x3 row-major matrix, identity and transpose.
  {
    std::vector<float> src = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f};
    tensor_reorder::tensor_view v{};
    v.dtype = tensor_reorder::dtype::float32;
    v.ndim = 2;
    v.shape[0] = 2;
    v.shape[1] = 3;
    v.stride[0] = 3;
    v.stride[1] = 1;
    v.data = src.data();
    const int perm_id[2] = {0, 1};
    const int perm_tr[2] = {1, 0};

    std::vector<float> dst(6, 0.0f);
    TR_CHECK(permute(v, perm_id, dst.data()).ok());
    const std::vector<float> want_id = {1, 2, 3, 4, 5, 6};
    TR_CHECK(dst == want_id);

    std::fill(dst.begin(), dst.end(), 0.0f);
    TR_CHECK(permute(v, perm_tr, dst.data()).ok());
    const std::vector<float> want_tr = {1, 4, 2, 5, 3, 6};
    TR_CHECK(dst == want_tr);
  }

  // Negative-stride reverse view of the inner axis: base points at the last
  // element of each logical row; strides {3,-1}.
  {
    std::vector<float> backing = {1, 2, 3, 4, 5, 6};
    tensor_reorder::tensor_view v{};
    v.dtype = tensor_reorder::dtype::float32;
    v.ndim = 2;
    v.shape[0] = 2;
    v.shape[1] = 3;
    v.stride[0] = 3;
    v.stride[1] = -1;
    v.data = backing.data() + 2;  // coordinate (0,0) == backing[2] == 3
    const int perm_id[2] = {0, 1};
    const int perm_tr[2] = {1, 0};

    std::vector<float> dst(6, 0.0f);
    TR_CHECK(permute(v, perm_id, dst.data()).ok());
    const std::vector<float> want_rev = {3, 2, 1, 6, 5, 4};
    TR_CHECK(dst == want_rev);

    std::fill(dst.begin(), dst.end(), 0.0f);
    TR_CHECK(permute(v, perm_tr, dst.data()).ok());
    const std::vector<float> want_rev_tr = {3, 6, 2, 5, 1, 4};
    TR_CHECK(dst == want_rev_tr);
  }

  // Zero-stride broadcast along axis 0: both rows alias the same 3 elements.
  {
    std::vector<float> row = {10, 20, 30};
    tensor_reorder::tensor_view v{};
    v.dtype = tensor_reorder::dtype::float32;
    v.ndim = 2;
    v.shape[0] = 2;
    v.shape[1] = 3;
    v.stride[0] = 0;
    v.stride[1] = 1;
    v.data = row.data();
    const int perm_tr[2] = {1, 0};
    std::vector<float> dst(6, 0.0f);
    TR_CHECK(permute(v, perm_tr, dst.data()).ok());
    const std::vector<float> want_bcast = {10, 10, 20, 20, 30, 30};
    TR_CHECK(dst == want_bcast);
  }

  // 3D known mapping: shape {2,2,2}, values 0..7 row-major, perm {2,0,1}.
  {
    std::vector<int16_t> src(8);
    for (int i = 0; i < 8; ++i) src[i] = static_cast<int16_t>(i);
    tensor_reorder::tensor_view v{};
    v.dtype = tensor_reorder::dtype::int16;
    v.ndim = 3;
    v.shape[0] = 2;
    v.shape[1] = 2;
    v.shape[2] = 2;
    v.stride[0] = 4;
    v.stride[1] = 2;
    v.stride[2] = 1;
    v.data = src.data();
    const int perm[3] = {2, 0, 1};  // NumPy convention: out[c0,c1,c2]=src[c1,c2,c0]
    std::vector<int16_t> dst(8, -1);
    TR_CHECK(permute(v, perm, dst.data()).ok());
    const std::vector<int16_t> want = {0, 2, 4, 6, 1, 3, 5, 7};
    TR_CHECK(dst == want);
  }

  // Zero-length dimension with null pointers must be a successful no-op.
  {
    tensor_reorder::tensor_view v{};
    v.dtype = tensor_reorder::dtype::int8;
    v.ndim = 2;
    v.shape[0] = 0;
    v.shape[1] = 4;
    v.stride[0] = 4;
    v.stride[1] = 1;
    v.data = nullptr;
    const int perm[2] = {1, 0};
    tensor_reorder::permute_stats stats{};
    TR_CHECK(permute_ex(v, perm, nullptr, {}, {}, &stats).ok());
    TR_CHECK(stats.elements == 0);
  }
}

std::vector<i64> canonical_strides(const std::vector<i64>& shape) {
  std::vector<i64> st(shape.size());
  st.back() = 1;
  for (int i = static_cast<int>(shape.size()) - 2; i >= 0; --i) {
    st[static_cast<std::size_t>(i)] =
        st[static_cast<std::size_t>(i + 1)] * shape[static_cast<std::size_t>(i + 1)];
  }
  return st;
}

std::vector<i64> make_strides(const std::vector<i64>& shape, int mode,
                              std::mt19937_64& rng) {
  const int d = static_cast<int>(shape.size());
  std::vector<i64> st = canonical_strides(shape);
  switch (mode) {
    case 0:
      break;  // compact contiguous
    case 1:  // arbitrary small signed strides
      for (int i = 0; i < d; ++i) st[i] = static_cast<i64>(rng() % 9) - 4;
      break;
    case 2:  // gapped canonical strides
      for (int i = 0; i < d; ++i) st[i] *= static_cast<i64>(1 + rng() % 3);
      break;
    case 3:  // randomly reversed axes
      for (int i = 0; i < d; ++i) {
        if (rng() & 1ULL) st[i] = -st[i];
      }
      break;
    case 4:  // zero-stride broadcast subset
      for (int i = 0; i < d; ++i) {
        if (rng() % 3 == 0) st[i] = 0;
      }
      break;
    default:  // perturbed mixed strides
      for (int i = 0; i < d; ++i) {
        st[i] = st[i] * static_cast<i64>(rng() % 3) +
                static_cast<i64>(rng() % 5) - 2;
      }
      break;
  }
  return st;
}

template <class T>
void exhaustive_small() {
  const std::vector<std::vector<i64>> shape_sets = {
      {2, 3}, {3, 2}, {2, 3, 2}, {3, 2, 3}, {2, 3, 2, 3}};
  const int stride_modes[] = {0, 1, 3, 4};
  std::uint64_t seed = 0x1234;
  for (const auto& shape : shape_sets) {
    const int d = static_cast<int>(shape.size());
    std::vector<int> perm(d);
    std::iota(perm.begin(), perm.end(), 0);
    do {
      for (int mode : stride_modes) {
        // Deterministic pseudo-random strides per (shape, mode, perm).
        std::mt19937_64 rng(seed++);
        const auto st = make_strides(shape, mode, rng);
        check_case<T>(shape, st, perm, seed * 7919ULL + 1);
        // Also force the single-thread path for a subset.
        if ((seed & 3ULL) == 0) {
          check_case<T>(shape, st, perm, seed * 7919ULL + 2, 1);
        }
      }
    } while (std::next_permutation(perm.begin(), perm.end()));
  }
}

template <class T>
void randomized_fuzz(int cases, std::uint64_t seed_base) {
  std::mt19937_64 rng(seed_base);
  const i64 prime_lengths[] = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 97,
                               101};
  for (int tc = 0; tc < cases; ++tc) {
    const int d = 2 + static_cast<int>(rng() % 7);  // 2..8
    std::vector<i64> shape(d);
    i64 product = 1;
    for (int i = 0; i < d; ++i) {
      const bool use_prime = (rng() % 3 == 0);
      i64 len;
      if (use_prime) {
        len = prime_lengths[rng() % (sizeof(prime_lengths) /
                                     sizeof(prime_lengths[0]))];
      } else {
        len = 1 + static_cast<i64>(rng() % 7);
      }
      if (product * len > 60000) len = 1 + static_cast<i64>(rng() % 4);
      shape[i] = len;
      product *= len;
    }
    if (product == 0) continue;
    const int mode = static_cast<int>(rng() % 6);
    const auto st = make_strides(shape, mode, rng);
    std::vector<int> perm(d);
    std::iota(perm.begin(), perm.end(), 0);
    std::shuffle(perm.begin(), perm.end(), rng);
    const int threads = (tc % 5 == 0) ? 1 : 0;
    check_case<T>(shape, st, perm, seed_base + static_cast<std::uint64_t>(tc) *
                                                 104729ULL,
                  threads);
  }
}

template <class T>
void medium_parallel_cases() {
  // Large enough to engage the parallel tile path; compared against naive.
  check_case<T>({4096, 2048}, canonical_strides({4096, 2048}), {1, 0},
                0xA11CE, 0);
  check_case<T>({1024, 1024, 4}, canonical_strides({1024, 1024, 4}),
                {1, 0, 2}, 0xB0B, 0);
  check_case<T>({257, 997, 16}, canonical_strides({257, 997, 16}),
                {2, 0, 1}, 0xC0FFEE, 0);
  check_case<T>({128, 64, 32, 16}, canonical_strides({128, 64, 32, 16}),
                {3, 1, 0, 2}, 0xD00D, 1);  // explicit serial

  // Caller-provided workspace must produce identical results and never exceed
  // its capacity.
  const std::vector<i64> shape = {1024, 1024};
  const auto st = canonical_strides(shape);
  const std::vector<int> perm = {1, 0};
  StridedSource<T> src(shape, st, 0xE120);
  std::vector<T> expected(static_cast<std::size_t>(shape[0] * shape[1]));
  std::vector<T> actual(expected.size(), T{0});
  tensor_reorder::naive_permute<T>(src.base_ptr, shape.data(), st.data(), 2,
                                   perm.data(), expected.data());
  std::vector<std::byte> ws_storage(256 * 1024);
  tensor_reorder::workspace ws{ws_storage.data(), ws_storage.size()};
  tensor_reorder::permute_config cfg{};
  tensor_reorder::permute_stats stats{};
  tensor_reorder::status stt =
      tensor_reorder::permute_ex(src.view(), perm.data(), actual.data(), ws,
                                 cfg, &stats);
  TR_CHECK(stt.ok());
  TR_CHECK(stats.scratch_bytes <= ws_storage.size());
  TR_CHECK(actual == expected);

  // Tiny workspace forces geometry shrinking rather than failure.
  std::vector<std::byte> tiny_ws(32);
  tensor_reorder::workspace tiny{tiny_ws.data(), tiny_ws.size()};
  std::vector<T> actual2(expected.size(), T{0});
  stt = tensor_reorder::permute_ex(src.view(), perm.data(), actual2.data(),
                                   tiny, cfg, nullptr);
  TR_CHECK(stt.ok());
  TR_CHECK(actual2 == expected);

  // A workspace with no usable capacity is a clean error for every dtype.
  tensor_reorder::workspace bad{tiny_ws.data(), 0};
  stt = tensor_reorder::permute_ex(src.view(), perm.data(), actual2.data(),
                                   bad, cfg, nullptr);
  TR_CHECK(!stt.ok());
  TR_CHECK(stt.code == tensor_reorder::status_code::bad_workspace);
}

void byte_exact_random_bits() {
  // Random bit patterns (including NaN payloads) must be copied bit-exactly.
  std::mt19937_64 rng(0xBEEF);
  constexpr int d = 3;
  const std::vector<i64> shape = {17, 31, 5};
  const auto st = canonical_strides(shape);
  const std::vector<int> perm = {2, 0, 1};
  const i64 n = shape[0] * shape[1] * shape[2];
  std::vector<std::uint32_t> bits(static_cast<std::size_t>(n));
  for (auto& b : bits) b = static_cast<std::uint32_t>(rng());
  std::vector<float> src(n);
  std::memcpy(src.data(), bits.data(), static_cast<std::size_t>(n) * 4);
  std::vector<float> expected(n), actual(n);
  tensor_reorder::naive_permute<float>(src.data(), shape.data(), st.data(), d,
                                       perm.data(), expected.data());
  tensor_reorder::tensor_view v{};
  v.dtype = tensor_reorder::dtype::float32;
  v.ndim = d;
  for (int i = 0; i < d; ++i) {
    v.shape[i] = shape[i];
    v.stride[i] = st[i];
  }
  v.data = src.data();
  TR_CHECK(tensor_reorder::permute(v, perm.data(), actual.data()).ok());
  TR_CHECK(std::memcmp(actual.data(), expected.data(),
                       static_cast<std::size_t>(n) * sizeof(float)) == 0);
}

}  // namespace

int main() {
  std::printf("== golden mappings ==\n");
  run_golden_cases();

  std::printf("== exhaustive small permutations (float32) ==\n");
  exhaustive_small<float>();
  std::printf("== exhaustive small permutations (int16) ==\n");
  exhaustive_small<std::int16_t>();
  std::printf("== exhaustive small permutations (int8) ==\n");
  exhaustive_small<std::int8_t>();

  std::printf("== randomized fuzz (float32) ==\n");
  randomized_fuzz<float>(220, 0xF100);
  std::printf("== randomized fuzz (int16) ==\n");
  randomized_fuzz<std::int16_t>(220, 0x1160);
  std::printf("== randomized fuzz (int8) ==\n");
  randomized_fuzz<std::int8_t>(220, 0x1808);

  std::printf("== byte-exact random bit patterns ==\n");
  byte_exact_random_bits();

  std::printf("== medium parallel + workspace cases ==\n");
  medium_parallel_cases<float>();
  medium_parallel_cases<std::int16_t>();
  medium_parallel_cases<std::int8_t>();

  std::printf("\ncorrectness: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
