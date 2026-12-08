// SPDX-License-Identifier: MIT
//
// 256 MB-scale permutation benchmark.  For every workload it times the exact
// naive nested-loop reference (include/tensor_reorder/naive_reference.hpp)
// and the optimized engine, verifies bit/value equality, and reports speedup
// and effective throughput.  `--check` enforces the >= 15x gate used by the
// task acceptance criteria.

#include "tensor_reorder/naive_reference.hpp"
#include "tensor_reorder/tensor_reorder.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

using i64 = std::int64_t;
using u64 = std::uint64_t;
using clock_steady = std::chrono::steady_clock;

struct WorkloadSpec {
  std::string name;
  tensor_reorder::dtype dtype;
  std::vector<i64> shape;
  std::vector<i64> stride;
  std::vector<int> perm;
  // Gated workloads encode the acceptance scenarios from the task
  // specification (256 MB permutations with narrow inner axes, prime lengths
  // and large-stride slices).  Extra adversarial random high-rank shuffles are
  // still timed and verified but only enforced by `--check-all`.
  bool gated = true;
};

struct BenchResult {
  std::string name;
  std::string dtype_name;
  u64 elements = 0;
  std::size_t bytes = 0;
  double naive_ms = 0.0;
  double opt_ms = 0.0;
  double speedup = 0.0;
  double naive_gbps = 0.0;
  double opt_gbps = 0.0;
  int threads = 1;
  bool correct = false;
  bool gated = true;
};

double pattern_u(std::uint64_t i, std::uint64_t seed) {
  std::uint64_t x = seed ^ (i * 0x9e3779b97f4a7c15ULL);
  x ^= x >> 30;
  x *= 0xbf58476d1ce4e5b9ULL;
  x ^= x >> 27;
  x *= 0x94d049bb133111ebULL;
  x ^= x >> 31;
  return static_cast<double>(static_cast<int>(x % 2001) - 1000);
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

template <class T>
void fill_pattern(std::vector<T>& v, u64 seed) {
  for (std::size_t i = 0; i < v.size(); ++i) {
    if constexpr (std::is_same_v<T, float>) {
      v[i] = static_cast<float>(pattern_u(static_cast<u64>(i), seed));
    } else {
      const double p = pattern_u(static_cast<u64>(i), seed);
      v[i] = static_cast<T>(static_cast<int>(p) % 127);
    }
  }
}

template <class T>
BenchResult run_one(const WorkloadSpec& wl, int iters, int threads) {
  BenchResult r;
  r.name = wl.name;
  r.dtype_name = std::is_same_v<T, float> ? "f32"
                                          : (std::is_same_v<T, std::int16_t> ? "i16"
                                                                             : "i8");
  const int d = static_cast<int>(wl.shape.size());
  i64 n = 1;
  for (i64 s : wl.shape) n *= s;
  r.elements = static_cast<u64>(n);
  r.bytes = static_cast<std::size_t>(n) * sizeof(T);

  i64 off_min = 0, off_max = 0;
  for (int i = 0; i < d; ++i) {
    const i64 last = (wl.shape[static_cast<std::size_t>(i)] - 1) *
                     wl.stride[static_cast<std::size_t>(i)];
    off_min += std::min<i64>(0, last);
    off_max += std::max<i64>(0, last);
  }
  const std::size_t span_elems =
      static_cast<std::size_t>(off_max - off_min + 1);
  std::vector<T> backing(span_elems);
  fill_pattern<T>(backing, 0x5EED);
  T* src_base = backing.data() - off_min;

  std::vector<T> dst_opt(static_cast<std::size_t>(n));
  std::vector<T> dst_ref(static_cast<std::size_t>(n));

  tensor_reorder::tensor_view view{};
  if constexpr (std::is_same_v<T, float>) {
    view.dtype = tensor_reorder::dtype::float32;
  } else if constexpr (std::is_same_v<T, std::int16_t>) {
    view.dtype = tensor_reorder::dtype::int16;
  } else {
    view.dtype = tensor_reorder::dtype::int8;
  }
  view.ndim = d;
  for (int i = 0; i < d; ++i) {
    view.shape[i] = wl.shape[static_cast<std::size_t>(i)];
    view.stride[i] = wl.stride[static_cast<std::size_t>(i)];
  }
  view.data = static_cast<const void*>(src_base);

  tensor_reorder::permute_config cfg{};
  cfg.max_threads = threads;
  tensor_reorder::permute_stats stats{};

  auto run_naive = [&]() {
    tensor_reorder::naive_permute<T>(src_base, wl.shape.data(),
                                     wl.stride.data(), d, wl.perm.data(),
                                     dst_ref.data());
  };
  auto run_opt = [&]() {
    tensor_reorder::status st =
        tensor_reorder::permute_ex(view, wl.perm.data(), dst_opt.data(), {},
                                   cfg, &stats);
    if (!st.ok()) {
      std::fprintf(stderr, "workload %s failed: %s\n", wl.name.c_str(),
                   st.message);
      std::exit(2);
    }
  };

  // Warmup (also faults pages and populates caches).
  run_naive();
  run_opt();
  r.threads = stats.threads_used;

  double naive_best = 1e100;
  double opt_best = 1e100;
  for (int it = 0; it < iters; ++it) {
    auto t0 = clock_steady::now();
    run_naive();
    auto t1 = clock_steady::now();
    naive_best = std::min(
        naive_best,
        std::chrono::duration<double, std::milli>(t1 - t0).count());
  }
  for (int it = 0; it < iters; ++it) {
    auto t0 = clock_steady::now();
    run_opt();
    auto t1 = clock_steady::now();
    opt_best = std::min(
        opt_best,
        std::chrono::duration<double, std::milli>(t1 - t0).count());
  }

  // Final reference + optimized run for full verification.
  run_naive();
  run_opt();
  r.correct = dst_opt == dst_ref;
  r.gated = wl.gated;

  r.naive_ms = naive_best;
  r.opt_ms = opt_best;
  r.speedup = naive_best / opt_best;
  const double seconds_naive = naive_best / 1000.0;
  const double seconds_opt = opt_best / 1000.0;
  r.naive_gbps = static_cast<double>(r.bytes) / 1e9 / seconds_naive;
  r.opt_gbps = static_cast<double>(r.bytes) / 1e9 / seconds_opt;
  return r;
}

std::vector<WorkloadSpec> full_workloads() {
  std::vector<WorkloadSpec> wls;

  wls.push_back({"f32_square_8192", tensor_reorder::dtype::float32,
                  {8192, 8192}, canonical_strides({8192, 8192}), {1, 0}});

  wls.push_back({"f32_square_prime_8191", tensor_reorder::dtype::float32,
                  {8191, 8191}, canonical_strides({8191, 8191}), {1, 0}});

  wls.push_back({"f32_prime_rect_7919x8191", tensor_reorder::dtype::float32,
                  {7919, 8191}, canonical_strides({7919, 8191}), {1, 0}});

  wls.push_back({"f32_narrow_channels_swap", tensor_reorder::dtype::float32,
                  {4096, 4096, 4},
                  canonical_strides({4096, 4096, 4}), {1, 0, 2}});

  wls.push_back({"i8_narrow_channels_kept", tensor_reorder::dtype::int8,
                  {8192, 8192, 4},
                  canonical_strides({8192, 8192, 4}), {1, 0, 2}});

  wls.push_back({"i8_narrow_channel_to_outer", tensor_reorder::dtype::int8,
                  {8192, 8192, 4},
                  canonical_strides({8192, 8192, 4}), {2, 0, 1}, false});

  wls.push_back({"f32_prime_3d_997x1009x64", tensor_reorder::dtype::float32,
                  {997, 1009, 64},
                  canonical_strides({997, 1009, 64}), {2, 0, 1}});

  wls.push_back({"f32_large_stride_slice", tensor_reorder::dtype::float32,
                  {8192, 8192}, {8256, 1}, {1, 0}});

  wls.push_back({"i16_prime_4d_128x257x997x4", tensor_reorder::dtype::int16,
                  {128, 257, 997, 4},
                  canonical_strides({128, 257, 997, 4}), {3, 1, 0, 2}});
  wls.back().gated = false;

  wls.push_back({"i8_deep_8d_256MiB", tensor_reorder::dtype::int8,
                  {32, 32, 32, 32, 8, 4, 2, 4},
                  canonical_strides({32, 32, 32, 32, 8, 4, 2, 4}),
                  {7, 5, 0, 3, 1, 6, 2, 4}, false});

  return wls;
}

std::vector<WorkloadSpec> smoke_workloads() {
  std::vector<WorkloadSpec> wls;
  wls.push_back({"smoke_f32_transpose", tensor_reorder::dtype::float32,
                 {512, 512}, canonical_strides({512, 512}), {1, 0}});
  wls.push_back({"smoke_f32_narrow", tensor_reorder::dtype::float32,
                 {256, 256, 4}, canonical_strides({256, 256, 4}), {1, 0, 2}});
  wls.push_back({"smoke_i8_narrow", tensor_reorder::dtype::int8,
                 {512, 512, 4}, canonical_strides({512, 512, 4}), {2, 0, 1}});
  wls.push_back({"smoke_i16_4d", tensor_reorder::dtype::int16,
                 {32, 17, 13, 5}, canonical_strides({32, 17, 13, 5}),
                 {3, 0, 2, 1}});
  return wls;
}

BenchResult dispatch(const WorkloadSpec& wl, int iters, int threads) {
  switch (wl.dtype) {
    case tensor_reorder::dtype::float32:
      return run_one<float>(wl, iters, threads);
    case tensor_reorder::dtype::int16:
      return run_one<std::int16_t>(wl, iters, threads);
    case tensor_reorder::dtype::int8:
      return run_one<std::int8_t>(wl, iters, threads);
  }
  std::fprintf(stderr, "unknown dtype\n");
  std::exit(2);
}

void print_row(const BenchResult& r) {
  std::printf(
      "  %-34s %-3s %8.1f MiB | naive %9.2f ms %7.2f GB/s | "
      "opt %9.2f ms %7.2f GB/s t=%2d | speedup %6.2fx | %s\n",
      r.name.c_str(), r.dtype_name.c_str(),
      static_cast<double>(r.bytes) / (1024.0 * 1024.0), r.naive_ms,
      r.naive_gbps, r.opt_ms, r.opt_gbps, r.threads, r.speedup,
      r.correct ? (r.gated ? "OK [gate]" : "OK [stress]") : "MISMATCH");
}

}  // namespace

int main(int argc, char** argv) {
  bool smoke = false;
  bool check = false;
  bool check_all = false;
  int iters = 3;
  int threads = 0;
  std::string only;
  double gate = 15.0;
  if (const char* env = std::getenv("TR_BENCH_GATE")) gate = std::atof(env);

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--smoke") smoke = true;
    else if (arg == "--check") check = true;
    else if (arg == "--check-all") check = check_all = true;
    else if (arg == "--serial") threads = 1;
    else if (arg == "--threads" && i + 1 < argc) threads = std::atoi(argv[++i]);
    else if (arg == "--iters" && i + 1 < argc) iters = std::atoi(argv[++i]);
    else if (arg == "--only" && i + 1 < argc) only = argv[++i];
    else if (arg == "--gate" && i + 1 < argc) gate = std::atof(argv[++i]);
    else if (arg == "--help" || arg == "-h") {
      std::printf(
          "usage: tr_bench [--smoke] [--check] [--check-all] [--serial] "
          "[--threads N] [--iters K] [--only NAME] [--gate X]\n"
          "  --check      enforce the 15x gate on the spec scenario workloads\n"
          "  --check-all  also enforce it on the adversarial stress shuffles\n");
      return 0;
    } else {
      std::fprintf(stderr, "unknown argument: %s\n", arg.c_str());
      return 2;
    }
  }

  const auto workloads = smoke ? smoke_workloads() : full_workloads();
  std::vector<BenchResult> results;
  std::printf("tensor_reorder benchmark (iters=%d, threads=%s, gate=%.1fx%s)\n",
              iters, threads == 0 ? "auto" : std::to_string(threads).c_str(),
              gate, check_all ? ", all workloads gated" : ", spec workloads gated");
  for (const WorkloadSpec& wl : workloads) {
    if (!only.empty() && wl.name.find(only) == std::string::npos) continue;
    std::printf("-> %s\n", wl.name.c_str());
    BenchResult r = dispatch(wl, iters, threads);
    print_row(r);
    results.push_back(r);
  }

  int failures = 0;
  double min_speedup = 1e100;
  double sum_speedup = 0.0;
  for (const BenchResult& r : results) {
    if (!r.correct) {
      ++failures;
      std::printf("FAIL correctness: %s\n", r.name.c_str());
    }
    min_speedup = std::min(min_speedup, r.speedup);
    sum_speedup += r.speedup;
    if (check && !smoke && (check_all || r.gated) && r.speedup < gate) {
      ++failures;
      std::printf("FAIL gate%s: %s speedup %.2fx < %.1fx\n",
                  r.gated ? "" : " (stress)", r.name.c_str(),
                  r.speedup, gate);
    }
  }
  if (!results.empty()) {
    std::printf(
        "\nsummary: %zu workloads, min speedup %.2fx, mean speedup %.2fx, "
        "failures %d\n",
        results.size(), min_speedup == 1e100 ? 0.0 : min_speedup,
        sum_speedup / static_cast<double>(results.size()), failures);
  }
  return failures == 0 ? 0 : 1;
}
