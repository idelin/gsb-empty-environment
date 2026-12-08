// SPDX-License-Identifier: MIT
// Shared test utilities: deterministic patterns, alias-safe strided buffers,
// and check macros.

#pragma once

#include "tensor_reorder/naive_reference.hpp"
#include "tensor_reorder/tensor_reorder.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <type_traits>
#include <vector>

namespace trtest {

inline int g_checks = 0;
inline int g_failures = 0;

inline std::string shape_to_string(const std::vector<std::int64_t>& shape);

#define TR_CHECK(cond)                                                                             \
  do {                                                                                             \
    ++::trtest::g_checks;                                                                          \
    if (!(cond)) {                                                                                 \
      ++::trtest::g_failures;                                                                      \
      std::printf("  CHECK FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                         \
    }                                                                                              \
  } while (0)

#define TR_CHECK_EQ(a, b)                                                                          \
  do {                                                                                             \
    ++::trtest::g_checks;                                                                          \
    const auto tr_a_ = (a);                                                                        \
    const auto tr_b_ = (b);                                                                        \
    if (!(tr_a_ == tr_b_)) {                                                                       \
      ++::trtest::g_failures;                                                                      \
      std::printf("  CHECK FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b,    \
                  static_cast<long long>(tr_a_),                                                   \
                  static_cast<long long>(tr_b_));                                                  \
    }                                                                                              \
  } while (0)

template <class T>
[[nodiscard]] T pattern_value(std::uint64_t index, std::uint64_t seed) {
  if constexpr (std::is_same_v<T, float>) {
    std::mt19937_64 rng(seed ^ (index * 0x9e3779b97f4a7c15ULL));
    return static_cast<float>(static_cast<int>(rng() % 2001) - 1000);
  } else {
    std::uint64_t x = seed ^ (index * 0x9e3779b97f4a7c15ULL);
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return static_cast<T>(static_cast<int>(x % 257) - 128);
  }
}

template <class T>
[[nodiscard]] tensor_reorder::dtype dtype_of() {
  if constexpr (std::is_same_v<T, float>) {
    return tensor_reorder::dtype::float32;
  } else if constexpr (std::is_same_v<T, std::int16_t>) {
    return tensor_reorder::dtype::int16;
  } else {
    return tensor_reorder::dtype::int8;
  }
}

/// Owns a backing store covering every address reached by an arbitrary signed
/// stride description.  `base()` is the pointer at coordinate (0,...,0) and
/// may sit inside the allocation for negative strides.
template <class T>
struct StridedSource {
  std::vector<T> backing;
  T* base_ptr = nullptr;
  std::vector<std::int64_t> shape;
  std::vector<std::int64_t> stride;
  std::int64_t off_min = 0;
  std::int64_t off_max = 0;

  StridedSource(std::vector<std::int64_t> sh,
                std::vector<std::int64_t> st, std::uint64_t seed)
      : shape(std::move(sh)), stride(std::move(st)) {
    for (std::size_t i = 0; i < shape.size(); ++i) {
      const std::int64_t last = (shape[i] - 1) * stride[i];
      off_min += std::min<std::int64_t>(0, last);
      off_max += std::max<std::int64_t>(0, last);
    }
    const std::size_t span =
        static_cast<std::size_t>(off_max - off_min + 1);
    backing.resize(span);
    for (std::size_t i = 0; i < span; ++i) {
      backing[i] = pattern_value<T>(i, seed);
    }
    base_ptr = backing.data() - off_min;
  }

  [[nodiscard]] tensor_reorder::tensor_view view() const {
    tensor_reorder::tensor_view v{};
    v.dtype = dtype_of<T>();
    v.ndim = static_cast<int>(shape.size());
    for (int i = 0; i < v.ndim; ++i) {
      v.shape[i] = shape[static_cast<std::size_t>(i)];
      v.stride[i] = stride[static_cast<std::size_t>(i)];
    }
    v.data = static_cast<const void*>(base_ptr);
    return v;
  }
};

/// Run one permutation case through both the library and the naive reference
/// and compare every output element.  `threads` selects serial (1) or auto (0).
template <class T>
void check_case(const std::vector<std::int64_t>& shape,
                const std::vector<std::int64_t>& stride,
                const std::vector<int>& perm, std::uint64_t seed,
                int threads = 0, bool verbose = false) {
  StridedSource<T> src(shape, stride, seed);
  const int ndim = static_cast<int>(shape.size());
  std::vector<std::int64_t> out_shape(ndim);
  std::int64_t total = 1;
  for (int k = 0; k < ndim; ++k) {
    out_shape[k] = shape[static_cast<std::size_t>(perm[k])];
    total *= out_shape[k];
  }

  std::vector<T> expected(static_cast<std::size_t>(total));
  std::vector<T> actual(static_cast<std::size_t>(total), T{-77});

  tensor_reorder::permute_config cfg{};
  cfg.max_threads = threads;
  tensor_reorder::permute_stats stats{};
  if (std::getenv("TR_DEBUG_CASES") != nullptr) {
    std::fprintf(stderr,
                 "CASE T=%s ndim=%d shape=[%s] stride=[%s] perm=[",
                 std::is_same_v<T, float> ? "f32"
                                          : (std::is_same_v<T, std::int16_t> ? "i16" : "i8"),
                 ndim, shape_to_string(shape).c_str(),
                 [&] { std::string s; for (auto x : stride) { s += std::to_string(x); s += ","; } return s; }()
                     .c_str());
    for (int k = 0; k < ndim; ++k) std::fprintf(stderr, "%d%s", perm[k], k + 1 < ndim ? "," : "");
    std::fprintf(stderr, "] threads=%d total=%lld\n", threads,
                 static_cast<long long>(total));
  }
  tensor_reorder::status st =
      tensor_reorder::permute_ex(src.view(), perm.data(), actual.data(), {},
                                 cfg, &stats);
  if (!st.ok()) {
    TR_CHECK(false);
    std::printf("    permute failed: %s (shape=%s seed=%llu)\n", st.message,
                shape_to_string(shape).c_str(),
                static_cast<unsigned long long>(seed));
    return;
  }
  TR_CHECK(stats.elements == static_cast<std::uint64_t>(total));
  TR_CHECK(stats.scratch_bytes <= tensor_reorder::kMaxScratchBytes);

  tensor_reorder::naive_permute<T>(src.base_ptr, shape.data(), stride.data(),
                                   ndim, perm.data(), expected.data());
  for (std::size_t i = 0; i < expected.size(); ++i) {
    if (!(actual[i] == expected[i])) {
      TR_CHECK(false);
      std::printf("    mismatch at output index %zu: got %lld expected %lld\n",
                  i, static_cast<long long>(actual[i]),
                  static_cast<long long>(expected[i]));
      break;
    }
  }
  if (verbose) {
    std::printf("    ok ndim=%d N=%lld threads=%d scratch=%zu\n", ndim,
                static_cast<long long>(total), stats.threads_used,
                stats.scratch_bytes);
  }
}

inline std::string shape_to_string(const std::vector<std::int64_t>& shape) {
  std::string s = "{";
  for (std::size_t i = 0; i < shape.size(); ++i) {
    if (i) s += ",";
    s += std::to_string(shape[i]);
  }
  s += "}";
  return s;
}

}  // namespace trtest
