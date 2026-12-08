#include "gsb/image_packing.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

using gsb::image_packing::Image;
using gsb::image_packing::PackedCanvas;
using gsb::image_packing::PackingConfig;
using gsb::image_packing::Placement;
using gsb::image_packing::pack_rgb_batch;

namespace {

using u32 = std::uint32_t;
using u64 = std::uint64_t;
using usize = std::size_t;
using u8 = std::uint8_t;
using Clock = std::chrono::steady_clock;

u32 next_random(u32& state) {
  state = state * 1664525u + 1013904223u;
  return state;
}

std::vector<Image> make_workload(usize image_count, u32 seed,
                                 std::array<u64, 3>& expected_checksum) {
  std::vector<Image> images;
  images.reserve(image_count);
  u32 state = seed;
  expected_checksum.fill(0);

  for (usize index = 0; index < image_count; ++index) {
    const u32 roll = next_random(state) % 100;
    u32 width;
    u32 height;
    if (roll < 35) {
      width = 32 + next_random(state) % 129;
      height = 32 + next_random(state) % 189;
    } else if (roll < 75) {
      width = 128 + next_random(state) % 385;
      height = 96 + next_random(state) % 673;
    } else {
      width = 512 + next_random(state) % 449;
      height = 256 + next_random(state) % 845;
    }

    Image image;
    image.width = width;
    image.height = height;
    image.rgb_hwc.resize(static_cast<usize>(width) * height * 3u);
    for (usize byte_index = 0; byte_index < image.rgb_hwc.size();
         ++byte_index) {
      const u8 value = static_cast<u8>(next_random(state) >> 24);
      image.rgb_hwc[byte_index] = value;
      expected_checksum[byte_index % 3] += value;
    }
    images.push_back(std::move(image));
  }
  return images;
}

double elapsed_ms(const Clock::time_point& begin,
                 const Clock::time_point& end) {
  return std::chrono::duration<double, std::milli>(end - begin).count();
}

double median_ms(std::vector<double> values) {
  std::sort(values.begin(), values.end());
  if (values.empty()) return 0.0;
  return values[values.size() / 2];
}

struct NaiveResult {
  std::vector<std::uint8_t> chw;
  u32 height = 0;
  u32 stride = 0;
  std::array<u64, 3> checksum{};
};

#if defined(__clang__)
#pragma clang optimize off
#elif defined(__GNUC__)
#pragma GCC push_options
#pragma GCC optimize("O0")
#elif defined(_MSC_VER)
#pragma optimize("", off)
#endif
NaiveResult run_naive_row_stack(const std::vector<Image>& images,
                                 u32 canvas_width) {
  NaiveResult result;
  result.stride = canvas_width;
  u64 total_height = 0;
  for (const Image& image : images) total_height += image.height;
  result.height = static_cast<u32>(total_height);

  const usize plane_bytes =
      static_cast<usize>(result.stride) * result.height;
  result.chw.assign(plane_bytes * 3u, 0);

  u32 current_y = 0;
  for (const Image& image : images) {
    const u32 width = image.width;
    const u32 height = image.height;
    const usize source_stride = static_cast<usize>(width) * 3u;

    for (u32 y = 0; y < height; ++y) {
      const std::uint8_t* source_row =
          image.rgb_hwc.data() + static_cast<usize>(y) * source_stride;
#if defined(__clang__)
#pragma clang loop vectorize(disable) interleave(disable)
#endif
      for (u32 x = 0; x < width; ++x) {
        for (u32 channel = 0; channel < 3; ++channel) {
          const std::uint8_t value =
              source_row[static_cast<usize>(x) * 3u + channel];
          const usize destination =
              static_cast<usize>(channel) * plane_bytes +
              (static_cast<usize>(current_y) + y) * result.stride + x;
          result.chw[destination] = value;
          result.checksum[channel] += value;
        }
      }
    }
    current_y += height;
  }
  return result;
}
#if defined(__clang__)
#pragma clang optimize on
#elif defined(__GNUC__)
#pragma GCC pop_options
#elif defined(_MSC_VER)
#pragma optimize("", on)
#endif

bool verify_checksum(const PackedCanvas& canvas,
                     const std::array<u64, 3>& expected) {
  for (u32 channel = 0; channel < 3; ++channel) {
    u64 actual = 0;
    const std::uint8_t* plane = canvas.channel_data(channel);
    for (usize byte_index = 0; byte_index < canvas.plane_stride_bytes;
         ++byte_index) {
      actual += plane[byte_index];
    }
    if (actual != expected[channel]) {
      std::printf("checksum mismatch channel %u: expected %llu actual %llu\n",
                  channel, static_cast<unsigned long long>(expected[channel]),
                  static_cast<unsigned long long>(actual));
      return false;
    }
  }
  return true;
}

bool verify_zero_padding(const PackedCanvas& canvas) {
  std::vector<std::vector<std::pair<u32, u32>>> row_intervals(
      canvas.canvas_height);
  for (const Placement& placement : canvas.placements) {
    for (u32 y = placement.y; y < placement.y + placement.height; ++y) {
      row_intervals[y].emplace_back(placement.x,
                                     placement.x + placement.width);
    }
  }

  for (u32 y = 0; y < canvas.canvas_height; ++y) {
    std::vector<std::pair<u32, u32>>& intervals = row_intervals[y];
    std::sort(intervals.begin(), intervals.end());

    std::vector<std::pair<u32, u32>> merged;
    for (const auto& interval : intervals) {
      if (!merged.empty() && interval.first <= merged.back().second) {
        merged.back().second = std::max(merged.back().second, interval.second);
      } else {
        merged.push_back(interval);
      }
    }

    for (u32 channel = 0; channel < 3; ++channel) {
      const std::uint8_t* row =
          canvas.channel_data(channel) +
          static_cast<usize>(y) * canvas.row_stride_bytes;
      u32 cursor = 0;
      for (const auto& interval : merged) {
        for (u32 x = cursor; x < interval.first; ++x) {
          if (row[x] != 0) return false;
        }
        cursor = std::max(cursor, interval.second);
      }
      for (u32 x = cursor; x < canvas.row_stride_bytes; ++x) {
        if (row[x] != 0) return false;
      }
    }
  }
  return true;
}

usize parse_size(const char* text, usize fallback) {
  if (text == nullptr) return fallback;
  char* end = nullptr;
  const unsigned long long value = std::strtoull(text, &end, 10);
  if (end == text || *end != '\0') return fallback;
  return static_cast<usize>(value);
}

u32 parse_u32(const char* text, u32 fallback) {
  if (text == nullptr) return fallback;
  char* end = nullptr;
  const unsigned long value = std::strtoul(text, &end, 10);
  if (end == text || *end != '\0') return fallback;
  return static_cast<u32>(value);
}

} // namespace

int main(int argc, char** argv) {
  usize image_count = 384;
  u32 seed = 20261209u;
  u32 threads = 0;
  usize iterations = 7;
  bool check_acceptance = false;

  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--check") {
      check_acceptance = true;
    } else if (argument == "--images" && i + 1 < argc) {
      image_count = parse_size(argv[++i], image_count);
    } else if (argument == "--seed" && i + 1 < argc) {
      seed = parse_u32(argv[++i], seed);
    } else if (argument == "--threads" && i + 1 < argc) {
      threads = parse_u32(argv[++i], threads);
    } else if (argument == "--iterations" && i + 1 < argc) {
      iterations = parse_size(argv[++i], iterations);
    }
  }

  std::array<u64, 3> expected_checksum{};
  std::vector<Image> images = make_workload(image_count, seed,
                                           expected_checksum);
  constexpr u32 canvas_width = 1024;
  u64 total_image_pixels = 0;
  for (const Image& image : images) {
    total_image_pixels += static_cast<u64>(image.width) * image.height;
  }

  std::vector<double> naive_times;
  naive_times.reserve(5);
  NaiveResult naive;
  for (int run = 0; run < 5; ++run) {
    const Clock::time_point begin = Clock::now();
    naive = run_naive_row_stack(images, canvas_width);
    const Clock::time_point end = Clock::now();
    naive_times.push_back(elapsed_ms(begin, end));
  }
  const double naive_median = median_ms(naive_times);
  const double naive_utilization =
      static_cast<double>(total_image_pixels) /
      (static_cast<double>(canvas_width) * naive.height);
  const bool naive_checksum_ok = naive.checksum == expected_checksum;
  const u32 naive_height = naive.height;
  naive = NaiveResult{};

  PackingConfig config;
  config.canvas_width = canvas_width;
  config.row_alignment_bytes = 64;
  config.copy_threads = threads;

  {
    PackedCanvas warmup = pack_rgb_batch(images, config);
    if (!warmup.successful()) {
      std::printf("warmup pack failed: %s\n", warmup.message.c_str());
      return 1;
    }
  }

  std::vector<double> optimized_times;
  optimized_times.reserve(iterations);
  PackedCanvas optimized;
  for (usize run = 0; run < iterations; ++run) {
    const Clock::time_point begin = Clock::now();
    optimized = pack_rgb_batch(images, config);
    const Clock::time_point end = Clock::now();
    optimized_times.push_back(elapsed_ms(begin, end));
    if (!optimized.successful()) {
      std::printf("optimized pack failed: %s\n", optimized.message.c_str());
      return 1;
    }
  }
  const double optimized_median = median_ms(optimized_times);
  const double speedup = naive_median / optimized_median;
  const bool checksum_ok = verify_checksum(optimized, expected_checksum);
  const bool padding_ok = verify_zero_padding(optimized);
  const bool alignment_ok = optimized.row_stride_bytes % 64u == 0;

  std::printf("image_count=%zu\n", image_count);
  std::printf("seed=%u\n", seed);
  std::printf("naive_reference=direct_row_stack_plus_hwc_triple_nested_scalar_O0\n");
  std::printf("copy_threads=%u hardware_concurrency=%u\n", threads,
              std::thread::hardware_concurrency());
  std::printf("canvas_width=%u row_stride=%u optimized_height=%u\n",
              optimized.canvas_width, optimized.row_stride_bytes,
              optimized.canvas_height);
  std::printf("area_utilization=%.4f stride_utilization=%.4f\n",
              optimized.area_utilization, optimized.stride_utilization);
  std::printf("naive_row_stack_height=%u naive_utilization=%.4f\n",
              naive_height, naive_utilization);
  std::printf("naive_ms_median=%.3f optimized_ms_median=%.3f speedup=%.2fx\n",
              naive_median, optimized_median, speedup);
  std::printf("naive_times_ms=");
  for (double value : naive_times) std::printf("%.3f ", value);
  std::printf("\noptimized_times_ms=");
  for (double value : optimized_times) std::printf("%.3f ", value);
  std::printf("\n");
  std::printf("alignment_ok=%d checksum_ok=%d naive_checksum_ok=%d "
              "zero_padding_ok=%d\n",
              alignment_ok ? 1 : 0, checksum_ok ? 1 : 0,
              naive_checksum_ok ? 1 : 0, padding_ok ? 1 : 0);

  const bool performance_gate = speedup >= 16.0;
  const bool utilization_gate = optimized.area_utilization >= 0.88;
  const bool correctness_gate =
      checksum_ok && padding_ok && alignment_ok && naive_checksum_ok;
  const bool acceptance_passed =
      performance_gate && utilization_gate && correctness_gate;

  std::printf("gate_speedup_16x=%s gate_utilization_88pct=%s "
              "gate_correctness=%s ACCEPTANCE=%s\n",
              performance_gate ? "PASS" : "FAIL",
              utilization_gate ? "PASS" : "FAIL",
              correctness_gate ? "PASS" : "FAIL",
              acceptance_passed ? "PASS" : "FAIL");

  if (check_acceptance && !acceptance_passed) return 2;
  return acceptance_passed ? 0 : 3;
}
