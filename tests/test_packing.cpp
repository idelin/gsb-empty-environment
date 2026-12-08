#include "gsb/image_packing.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

using gsb::image_packing::Image;
using gsb::image_packing::ImageView;
using gsb::image_packing::PackedCanvas;
using gsb::image_packing::PackingConfig;
using gsb::image_packing::PackingPlan;
using gsb::image_packing::PackStatus;
using gsb::image_packing::Placement;
using gsb::image_packing::pack_rgb_batch;
using gsb::image_packing::plan_rgb_packing;

namespace {

int g_failures = 0;

void expect_true(bool condition, const std::string& message) {
  if (!condition) {
    ++g_failures;
    std::printf("FAIL: %s\n", message.c_str());
  }
}

std::uint8_t nonzero_pattern(std::uint32_t x, std::uint32_t y,
                              std::uint32_t channel, std::uint32_t salt) {
  const std::uint32_t value =
      (x * 131u + y * 977u + channel * 37u + salt * 17u) % 255u;
  return static_cast<std::uint8_t>(1u + value);
}

Image make_pattern_image(std::uint32_t width, std::uint32_t height,
                          std::uint32_t salt) {
  Image image;
  image.width = width;
  image.height = height;
  image.rgb_hwc.resize(static_cast<std::size_t>(width) * height * 3u);
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      for (std::uint32_t channel = 0; channel < 3; ++channel) {
        const std::size_t offset =
            (static_cast<std::size_t>(y) * width + x) * 3u + channel;
        image.rgb_hwc[offset] =
            nonzero_pattern(x, y, channel, salt);
      }
    }
  }
  return image;
}

void verify_zero_padding(const PackedCanvas& canvas) {
  std::vector<std::vector<std::pair<std::uint32_t, std::uint32_t>>>
      row_intervals(canvas.canvas_height);
  for (const Placement& placement : canvas.placements) {
    for (std::uint32_t y = placement.y; y < placement.y + placement.height;
         ++y) {
      row_intervals[y].emplace_back(placement.x,
                                    placement.x + placement.width);
    }
  }

  for (std::uint32_t y = 0; y < canvas.canvas_height; ++y) {
    std::vector<std::pair<std::uint32_t, std::uint32_t>>& intervals =
        row_intervals[y];
    std::sort(intervals.begin(), intervals.end());

    std::vector<std::pair<std::uint32_t, std::uint32_t>> merged;
    for (const auto& interval : intervals) {
      if (!merged.empty() && interval.first <= merged.back().second) {
        merged.back().second =
            std::max(merged.back().second, interval.second);
      } else {
        merged.push_back(interval);
      }
    }

    for (std::uint32_t channel = 0; channel < 3; ++channel) {
      const std::uint8_t* row =
          canvas.channel_data(channel) +
          static_cast<std::size_t>(y) * canvas.row_stride_bytes;
      std::uint32_t cursor = 0;
      for (const auto& interval : merged) {
        for (std::uint32_t x = cursor; x < interval.first; ++x) {
          expect_true(row[x] == 0,
                      "horizontal packing gap must contain zero padding");
        }
        cursor = std::max(cursor, interval.second);
      }
      for (std::uint32_t x = cursor; x < canvas.row_stride_bytes; ++x) {
        expect_true(row[x] == 0,
                    "64-byte row stride tail must contain zero padding");
      }
    }
  }
}

void verify_exact_rgb(const PackedCanvas& canvas,
                       const std::vector<Image>& images) {
  expect_true(canvas.successful(), "basic pack should succeed");
  expect_true(canvas.row_stride_bytes % 64u == 0,
              "row stride must be 64-byte aligned");
  expect_true(canvas.plane_stride_bytes ==
                  static_cast<std::size_t>(canvas.row_stride_bytes) *
                      canvas.canvas_height,
              "plane stride must equal row stride times canvas height");
  expect_true(canvas.chw_rgb.size() ==
                  static_cast<std::size_t>(3) * canvas.plane_stride_bytes,
              "CHW buffer size must contain three full planes");
  expect_true(canvas.placements.size() == images.size(),
              "every image must receive one placement");

  for (const Placement& placement : canvas.placements) {
    expect_true(placement.image_index < images.size(),
                "placement index must refer to an input image");
    if (placement.image_index >= images.size()) continue;

    const Image& image = images[placement.image_index];
    expect_true(placement.width == image.width &&
                    placement.height == image.height,
                "placement dimensions must match image dimensions");
    expect_true(static_cast<std::uint64_t>(placement.x) + placement.width <=
                    canvas.canvas_width,
                "placement must stay inside logical canvas width");
    expect_true(static_cast<std::uint64_t>(placement.y) + placement.height <=
                    canvas.canvas_height,
                "placement must stay inside canvas height");

    for (std::uint32_t y = 0; y < placement.height; ++y) {
      for (std::uint32_t x = 0; x < placement.width; ++x) {
        for (std::uint32_t channel = 0; channel < 3; ++channel) {
          const std::size_t source_offset =
              (static_cast<std::size_t>(y) * image.width + x) * 3u +
              channel;
          const std::size_t destination_offset =
              static_cast<std::size_t>(channel) * canvas.plane_stride_bytes +
              (static_cast<std::size_t>(placement.y) + y) *
                  canvas.row_stride_bytes +
              placement.x + x;
          expect_true(canvas.chw_rgb[destination_offset] ==
                          image.rgb_hwc[source_offset],
                      "HWC RGB pixel must be moved to the matching CHW plane");
        }
      }
    }
  }

  verify_zero_padding(canvas);
}

void test_basic_packing_and_clearing() {
  std::vector<Image> images;
  images.push_back(make_pattern_image(5, 4, 1));
  images.push_back(make_pattern_image(7, 3, 2));

  PackingConfig config;
  config.canvas_width = 16;
  config.row_alignment_bytes = 64;
  config.copy_threads = 1;

  const PackedCanvas first = pack_rgb_batch(images, config);
  verify_exact_rgb(first, images);

  const PackedCanvas second = pack_rgb_batch(images, config);
  expect_true(second.successful(), "deterministic repack should succeed");
  expect_true(first.chw_rgb == second.chw_rgb,
              "repeated packing must produce identical bytes");

  const auto plan = plan_rgb_packing(images, config);
  expect_true(plan.successful(), "planning API should succeed");
  expect_true(plan.placements.size() == images.size(),
              "plan should contain all placements");
}

void test_empty_batch() {
  PackingConfig config;
  config.canvas_width = 1024;
  config.row_alignment_bytes = 64;

  const std::vector<ImageView> empty_views;
  const PackedCanvas canvas = pack_rgb_batch(empty_views, config);
  expect_true(canvas.successful(), "empty batch is a successful no-op");
  expect_true(canvas.status == PackStatus::EmptyBatch,
              "empty batch should report EmptyBatch");
  expect_true(canvas.chw_rgb.empty(), "empty batch must not allocate pixels");
  expect_true(canvas.placements.empty(), "empty batch has no placements");
  expect_true(canvas.row_stride_bytes == 1024,
              "empty result still reports aligned row stride");

  const PackingPlan plan = plan_rgb_packing(nullptr, 0, config);
  expect_true(plan.status == PackStatus::EmptyBatch,
              "null pointer with zero count is an empty batch");
}

void test_padded_source_row_stride() {
  PackingConfig config;
  config.canvas_width = 20;
  config.row_alignment_bytes = 32;
  config.copy_threads = 1;

  constexpr std::uint32_t width = 4;
  constexpr std::uint32_t height = 3;
  constexpr std::size_t source_stride = width * 3u + 5u;

  Image image;
  image.width = width;
  image.height = height;
  image.source_row_stride_bytes = source_stride;
  image.rgb_hwc.assign(source_stride * height, 0xAA);
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      for (std::uint32_t channel = 0; channel < 3; ++channel) {
        image.rgb_hwc[static_cast<std::size_t>(y) * source_stride +
                      static_cast<std::size_t>(x) * 3u + channel] =
            nonzero_pattern(x, y, channel, 9);
      }
    }
  }

  std::vector<Image> images;
  images.push_back(std::move(image));
  const PackedCanvas canvas = pack_rgb_batch(images, config);
  expect_true(canvas.successful(), "padded source stride batch should succeed");
  expect_true(canvas.row_stride_bytes == 32,
              "row stride should round 20 pixels up to 32 bytes");
  verify_zero_padding(canvas);

  for (const Placement& placement : canvas.placements) {
    const Image& source_image = images[placement.image_index];
    for (std::uint32_t y = 0; y < placement.height; ++y) {
      for (std::uint32_t x = 0; x < placement.width; ++x) {
        for (std::uint32_t channel = 0; channel < 3; ++channel) {
          const std::size_t source_offset =
              static_cast<std::size_t>(y) *
                  source_image.source_row_stride_bytes +
              static_cast<std::size_t>(x) * 3u + channel;
          const std::size_t destination_offset =
              static_cast<std::size_t>(channel) * canvas.plane_stride_bytes +
              (static_cast<std::size_t>(placement.y) + y) *
                  canvas.row_stride_bytes +
              placement.x + x;
          expect_true(canvas.chw_rgb[destination_offset] ==
                          source_image.rgb_hwc[source_offset],
                      "padded HWC source stride must be honored");
        }
      }
    }
  }
}

void test_rejection() {
  PackingConfig config;
  config.canvas_width = 16;
  config.row_alignment_bytes = 64;

  const Image too_wide = make_pattern_image(17, 2, 3);
  const PackedCanvas wide_canvas = pack_rgb_batch(
      std::vector<Image>{too_wide}, config);
  expect_true(!wide_canvas.successful(), "image wider than canvas is rejected");
  expect_true(wide_canvas.status == PackStatus::ImageTooWide,
              "oversized width must report ImageTooWide");
  expect_true(wide_canvas.chw_rgb.empty(),
              "rejected image must not produce canvas bytes");

  PackingConfig tall_config = config;
  tall_config.max_canvas_height = 8;
  const Image too_tall = make_pattern_image(4, 9, 4);
  const PackedCanvas tall_canvas = pack_rgb_batch(
      std::vector<Image>{too_tall}, tall_config);
  expect_true(!tall_canvas.successful(), "image taller than limit is rejected");
  expect_true(tall_canvas.status == PackStatus::ImageTooTall,
              "oversized height must report ImageTooTall");

  PackingConfig fit_limit_config = config;
  fit_limit_config.max_canvas_height = 10;
  std::vector<Image> cannot_fit;
  cannot_fit.push_back(make_pattern_image(16, 8, 5));
  cannot_fit.push_back(make_pattern_image(16, 8, 6));
  const PackedCanvas limit_canvas = pack_rgb_batch(cannot_fit,
                                                  fit_limit_config);
  expect_true(!limit_canvas.successful(),
              "batch exceeding fixed canvas height must be rejected");
  expect_true(limit_canvas.status == PackStatus::CanvasHeightLimit,
              "collective overflow must report CanvasHeightLimit");

  ImageView null_view{4, 4, nullptr, 0};
  const PackedCanvas null_canvas =
      pack_rgb_batch(&null_view, 1, config);
  expect_true(null_canvas.status == PackStatus::NullPixelData,
              "null pixel pointer must be rejected");

  ImageView zero_size{0, 4, reinterpret_cast<const std::uint8_t*>(1), 0};
  const PackedCanvas zero_canvas =
      pack_rgb_batch(&zero_size, 1, config);
  expect_true(zero_canvas.status == PackStatus::InvalidImageSize,
              "zero dimensions must be rejected");
}

std::uint32_t deterministic_random(std::uint32_t& state) {
  state = state * 1664525u + 1013904223u;
  return state;
}

std::vector<Image> make_dimension_workload(std::size_t image_count,
                                            std::uint32_t seed, int profile) {
  std::vector<Image> images;
  images.reserve(image_count);
  std::uint32_t state = seed;

  for (std::size_t i = 0; i < image_count; ++i) {
    const std::uint32_t roll = deterministic_random(state) % 100;
    std::uint32_t width;
    std::uint32_t height;
    if (profile == 1) {
      width = 64 + deterministic_random(state) % 800;
      height = 128 + deterministic_random(state) % 1400;
    } else if (profile == 2) {
      width = 64 + deterministic_random(state) % 900;
      height = 64 + deterministic_random(state) % 900;
    } else if (roll < 35) {
      width = 32 + deterministic_random(state) % 129;
      height = 32 + deterministic_random(state) % 189;
    } else if (roll < 75) {
      width = 128 + deterministic_random(state) % 385;
      height = 96 + deterministic_random(state) % 673;
    } else {
      width = 512 + deterministic_random(state) % 449;
      height = 256 + deterministic_random(state) % 845;
    }

    Image image;
    image.width = width;
    image.height = height;
    image.rgb_hwc.assign(static_cast<std::size_t>(width) * height * 3u, 0);
    images.push_back(std::move(image));
  }
  return images;
}

void test_utilization_across_seeds() {
  struct Case {
    std::uint32_t seed;
    int profile;
  };
  const Case cases[] = {
      {101u, 0}, {202u, 0}, {303u, 0}, {404u, 0},
      {505u, 1}, {606u, 1}, {707u, 2}, {808u, 2},
  };

  for (const Case& test_case : cases) {
    std::vector<Image> images =
        make_dimension_workload(160, test_case.seed, test_case.profile);
    PackingConfig config;
    config.canvas_width = 1024;
    config.row_alignment_bytes = 64;
    config.copy_threads = 1;

    const PackedCanvas canvas = pack_rgb_batch(images, config);
    expect_true(canvas.successful(), "multi-seed packing should succeed");
    if (!canvas.successful()) continue;

    std::printf("seed-case seed=%u profile=%d height=%u utilization=%.4f\n",
                test_case.seed, test_case.profile, canvas.canvas_height,
                canvas.area_utilization);
    expect_true(canvas.row_stride_bytes % 64u == 0,
                "multi-seed row stride must stay 64-byte aligned");
    expect_true(canvas.area_utilization >= 0.88,
                "multi-seed canvas utilization must be at least 88%");
    expect_true(canvas.placements.size() == images.size(),
                "multi-seed placement count must match image count");
  }
}

void test_large_diverse_batch() {
  constexpr std::size_t kImageCount = 256;
  std::vector<Image> images;
  images.reserve(kImageCount);
  std::array<std::uint64_t, 3> expected_checksum{};
  std::uint32_t random_state = 0x12345678u;

  for (std::size_t i = 0; i < kImageCount; ++i) {
    const std::uint32_t roll = deterministic_random(random_state) % 100;
    std::uint32_t width;
    std::uint32_t height;
    if (roll < 35) {
      width = 32 + deterministic_random(random_state) % 129;
      height = 32 + deterministic_random(random_state) % 189;
    } else if (roll < 75) {
      width = 128 + deterministic_random(random_state) % 385;
      height = 96 + deterministic_random(random_state) % 673;
    } else {
      width = 512 + deterministic_random(random_state) % 449;
      height = 256 + deterministic_random(random_state) % 845;
    }

    Image image;
    image.width = width;
    image.height = height;
    image.rgb_hwc.resize(static_cast<std::size_t>(width) * height * 3u);
    for (std::size_t byte_index = 0;
         byte_index < image.rgb_hwc.size(); ++byte_index) {
      const std::uint8_t value =
          static_cast<std::uint8_t>(deterministic_random(random_state) >> 24);
      image.rgb_hwc[byte_index] = value;
      expected_checksum[byte_index % 3] += value;
    }
    images.push_back(std::move(image));
  }

  PackingConfig config;
  config.canvas_width = 1024;
  config.row_alignment_bytes = 64;
  config.copy_threads = 0;

  const PackedCanvas canvas = pack_rgb_batch(images, config);
  expect_true(canvas.successful(), "large diverse batch must pack successfully");
  if (!canvas.successful()) {
    std::printf("large batch error: %s\n", canvas.message.c_str());
    return;
  }

  std::printf("large batch: images=%zu height=%u stride=%u utilization=%.4f "
              "stride_utilization=%.4f bytes=%zu\n",
              images.size(), canvas.canvas_height,
              canvas.row_stride_bytes, canvas.area_utilization,
              canvas.stride_utilization, canvas.chw_rgb.size());

  expect_true(canvas.row_stride_bytes % 64u == 0,
              "large canvas row stride remains 64-byte aligned");
  expect_true(canvas.area_utilization >= 0.88,
              "diverse batch area utilization must be at least 88%");
  expect_true(canvas.placements.size() == kImageCount,
              "large batch placement count must match image count");

  for (std::size_t i = 0; i < canvas.placements.size(); ++i) {
    const Placement& a = canvas.placements[i];
    expect_true(static_cast<std::uint64_t>(a.x) + a.width <=
                    canvas.canvas_width,
                "large placement x bound");
    expect_true(static_cast<std::uint64_t>(a.y) + a.height <=
                    canvas.canvas_height,
                "large placement y bound");
    for (std::size_t j = i + 1; j < canvas.placements.size(); ++j) {
      const Placement& b = canvas.placements[j];
      const bool separated_x =
          static_cast<std::uint64_t>(a.x) + a.width <= b.x ||
          static_cast<std::uint64_t>(b.x) + b.width <= a.x;
      const bool separated_y =
          static_cast<std::uint64_t>(a.y) + a.height <= b.y ||
          static_cast<std::uint64_t>(b.y) + b.height <= a.y;
      expect_true(separated_x || separated_y,
                  "packed rectangles must not overlap");
    }
  }

  for (std::uint32_t channel = 0; channel < 3; ++channel) {
    std::uint64_t actual_checksum = 0;
    const std::uint8_t* plane = canvas.channel_data(channel);
    for (std::size_t byte_index = 0;
         byte_index < canvas.plane_stride_bytes; ++byte_index) {
      actual_checksum += plane[byte_index];
    }
    expect_true(actual_checksum == expected_checksum[channel],
                "parallel CHW copy must preserve every channel byte");
  }
}

} // namespace

int main() {
  test_basic_packing_and_clearing();
  test_empty_batch();
  test_padded_source_row_stride();
  test_rejection();
  test_large_diverse_batch();
  test_utilization_across_seeds();

  if (g_failures == 0) {
    std::printf("packing tests passed\n");
    return 0;
  }
  std::printf("packing tests failed: %d assertion(s)\n", g_failures);
  return 1;
}
