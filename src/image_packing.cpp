#include "gsb/image_packing.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <new>
#include <numeric>
#include <system_error>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace gsb::image_packing {

namespace {

using u32 = std::uint32_t;
using u64 = std::uint64_t;
using usize = std::size_t;

constexpr u32 kUnlimitedHeight = std::numeric_limits<u32>::max();

struct WorkItem {
  u32 width;
  u32 height;
  usize original_index;
};

struct GuillotineRect {
  u32 x;
  u32 y;
  u32 width;
  u32 height;
};

struct LayoutCandidate {
  std::vector<Placement> placements;
  u32 height = 0;
};

u64 rectangle_area(u32 width, u32 height) noexcept {
  return static_cast<u64>(width) * static_cast<u64>(height);
}

bool calculate_row_stride(const PackingConfig& config, u32& canvas_width,
                          u32& row_stride, PackStatus& status,
                          std::string& message) {
  if (config.canvas_width == 0) {
    status = PackStatus::InvalidArgument;
    message = "canvas_width must be positive";
    return false;
  }
  if (config.row_alignment_bytes == 0) {
    status = PackStatus::InvalidArgument;
    message = "row_alignment_bytes must be positive";
    return false;
  }

  const u64 width = static_cast<u64>(config.canvas_width);
  const u64 alignment = static_cast<u64>(config.row_alignment_bytes);
  const u64 padded = ((width + alignment - 1) / alignment) * alignment;
  if (padded > static_cast<u64>(std::numeric_limits<u32>::max())) {
    status = PackStatus::IntegerOverflow;
    message = "aligned row stride exceeds uint32 range";
    return false;
  }

  canvas_width = config.canvas_width;
  row_stride = static_cast<u32>(padded);
  status = PackStatus::Ok;
  message.clear();
  return true;
}

PackingPlan make_plan_error(PackStatus status, std::string message,
                            u32 canvas_width = 0, u32 row_stride = 0) {
  PackingPlan plan;
  plan.status = status;
  plan.message = std::move(message);
  plan.canvas_width = canvas_width;
  plan.row_stride_bytes = row_stride;
  return plan;
}

bool validate_and_prepare(const ImageView* images, usize image_count,
                          const PackingConfig& config, u32 canvas_width,
                          u32 row_stride, std::vector<WorkItem>& items,
                          u64& total_area, PackingPlan& error_plan) {
  items.clear();
  total_area = 0;

  if (image_count > static_cast<usize>(std::numeric_limits<u32>::max())) {
    error_plan = make_plan_error(PackStatus::IntegerOverflow,
                                 "image count exceeds uint32 placement range",
                                 canvas_width, row_stride);
    return false;
  }
  if (images == nullptr) {
    error_plan = make_plan_error(PackStatus::InvalidArgument,
                                 "image array pointer is null", canvas_width,
                                 row_stride);
    return false;
  }

  items.reserve(image_count);
  for (usize index = 0; index < image_count; ++index) {
    const ImageView& image = images[index];

    if (image.width == 0 || image.height == 0) {
      error_plan = make_plan_error(PackStatus::InvalidImageSize,
                                   "image dimensions must be positive",
                                   canvas_width, row_stride);
      return false;
    }
    if (image.rgb_hwc == nullptr) {
      error_plan = make_plan_error(PackStatus::NullPixelData,
                                   "RGB pixel pointer is null", canvas_width,
                                   row_stride);
      return false;
    }

    const u64 tight_row_bytes = rectangle_area(image.width, kRgbChannelCount);
    const u64 source_row_stride = image.source_row_stride_bytes == 0
                                      ? tight_row_bytes
                                      : static_cast<u64>(
                                            image.source_row_stride_bytes);
    if (source_row_stride < tight_row_bytes) {
      error_plan = make_plan_error(PackStatus::InvalidArgument,
                                   "source row stride is smaller than width * 3",
                                   canvas_width, row_stride);
      return false;
    }
    if (source_row_stride >
        static_cast<u64>(std::numeric_limits<u64>::max()) /
            static_cast<u64>(image.height)) {
      error_plan = make_plan_error(PackStatus::IntegerOverflow,
                                   "source image byte size overflows",
                                   canvas_width, row_stride);
      return false;
    }

    if (image.width > config.canvas_width) {
      error_plan = make_plan_error(PackStatus::ImageTooWide,
                                   "single image is wider than the fixed canvas",
                                   canvas_width, row_stride);
      error_plan.placements.push_back(Placement{
          static_cast<u32>(index), 0, 0, image.width, image.height});
      return false;
    }
    if (config.max_canvas_height != 0 &&
        image.height > config.max_canvas_height) {
      error_plan = make_plan_error(PackStatus::ImageTooTall,
                                   "single image is taller than the canvas limit",
                                   canvas_width, row_stride);
      error_plan.placements.push_back(Placement{
          static_cast<u32>(index), 0, 0, image.width, image.height});
      return false;
    }

    const u64 image_area = rectangle_area(image.width, image.height);
    if (total_area > std::numeric_limits<u64>::max() - image_area) {
      error_plan = make_plan_error(PackStatus::IntegerOverflow,
                                   "total image area overflows uint64",
                                   canvas_width, row_stride);
      return false;
    }
    total_area += image_area;
    items.push_back({image.width, image.height, index});
  }

  return true;
}

std::vector<size_t> make_sort_order(const std::vector<WorkItem>& items,
                                    int variant) {
  std::vector<size_t> order(items.size());
  std::iota(order.begin(), order.end(), static_cast<size_t>(0));

  const auto area_of = [&](size_t index) -> u64 {
    return rectangle_area(items[index].width, items[index].height);
  };

  std::sort(order.begin(), order.end(), [&](size_t left, size_t right) {
    const WorkItem& a = items[left];
    const WorkItem& b = items[right];

    switch (variant) {
    case 0:
      if (a.height != b.height) return a.height > b.height;
      if (a.width != b.width) return a.width > b.width;
      break;
    case 1:
      if (area_of(left) != area_of(right))
        return area_of(left) > area_of(right);
      if (a.height != b.height) return a.height > b.height;
      break;
    case 2: {
      const u32 a_long_side = std::max(a.width, a.height);
      const u32 b_long_side = std::max(b.width, b.height);
      if (a_long_side != b_long_side) return a_long_side > b_long_side;
      if (area_of(left) != area_of(right))
        return area_of(left) > area_of(right);
      break;
    }
    default:
      if (a.width != b.width) return a.width > b.width;
      if (a.height != b.height) return a.height > b.height;
      break;
    }
    return left < right;
  });

  return order;
}

bool pack_guillotine(const std::vector<WorkItem>& items, u32 canvas_width,
                     u32 height_limit, int order_variant, int fit_variant,
                     int split_variant, LayoutCandidate& candidate) {
  const std::vector<size_t> order = make_sort_order(items, order_variant);
  std::vector<GuillotineRect> free_rects;
  free_rects.reserve(items.size() + 1);
  free_rects.push_back(GuillotineRect{0, 0, canvas_width, height_limit});
  candidate.placements.assign(items.size(), Placement{});

  for (size_t order_position = 0; order_position < order.size();
       ++order_position) {
    const size_t item_position = order[order_position];
    const WorkItem& item = items[item_position];

    int best_rect = -1;
    std::array<u64, 4> best_score{};
    bool have_score = false;

    for (int rect_index = 0;
         rect_index < static_cast<int>(free_rects.size()); ++rect_index) {
      const GuillotineRect& rect = free_rects[static_cast<usize>(rect_index)];
      if (rect.width < item.width || rect.height < item.height) continue;

      const u32 width_remainder = rect.width - item.width;
      const u32 height_remainder = rect.height - item.height;
      const u64 short_side =
          std::min<u32>(width_remainder, height_remainder);
      const u64 long_side =
          std::max<u32>(width_remainder, height_remainder);

      std::array<u64, 4> score{};
      switch (fit_variant) {
      case 0:
        score = {rectangle_area(rect.width, rect.height) -
                     rectangle_area(item.width, item.height),
                 rect.y, rect.x, short_side};
        break;
      case 1:
        score = {short_side, long_side, rect.y, rect.x};
        break;
      default:
        score = {rect.y, rect.x, short_side, long_side};
        break;
      }

      if (!have_score ||
          std::lexicographical_compare(score.begin(), score.end(),
                                       best_score.begin(),
                                       best_score.end())) {
        have_score = true;
        best_rect = rect_index;
        best_score = score;
      }
    }

    if (best_rect < 0) return false;

    const GuillotineRect chosen =
        free_rects[static_cast<usize>(best_rect)];
    free_rects.erase(free_rects.begin() + best_rect);

    const Placement placement{static_cast<u32>(item.original_index),
                              chosen.x, chosen.y, item.width, item.height};
    candidate.placements[item_position] = placement;

    const u32 right_width = chosen.width - item.width;
    const u32 bottom_height = chosen.height - item.height;

    if (split_variant == 0) {
      if (right_width != 0) {
        free_rects.push_back(GuillotineRect{
            chosen.x + item.width, chosen.y, right_width, chosen.height});
      }
      if (bottom_height != 0) {
        free_rects.push_back(GuillotineRect{
            chosen.x, chosen.y + item.height, item.width, bottom_height});
      }
    } else if (split_variant == 1) {
      if (bottom_height != 0) {
        free_rects.push_back(GuillotineRect{
            chosen.x, chosen.y + item.height, chosen.width, bottom_height});
      }
      if (right_width != 0) {
        free_rects.push_back(GuillotineRect{
            chosen.x + item.width, chosen.y, right_width, item.height});
      }
    } else if (right_width < bottom_height) {
      if (right_width != 0) {
        free_rects.push_back(GuillotineRect{
            chosen.x + item.width, chosen.y, right_width, chosen.height});
      }
      if (bottom_height != 0) {
        free_rects.push_back(GuillotineRect{
            chosen.x, chosen.y + item.height, item.width, bottom_height});
      }
    } else {
      if (bottom_height != 0) {
        free_rects.push_back(GuillotineRect{
            chosen.x, chosen.y + item.height, chosen.width, bottom_height});
      }
      if (right_width != 0) {
        free_rects.push_back(GuillotineRect{
            chosen.x + item.width, chosen.y, right_width, item.height});
      }
    }
  }

  u32 height = 0;
  for (const Placement& placement : candidate.placements) {
    const u64 bottom =
        static_cast<u64>(placement.y) + placement.height;
    if (bottom > static_cast<u64>(height_limit) ||
        bottom > std::numeric_limits<u32>::max()) {
      return false;
    }
    height = std::max(height, static_cast<u32>(bottom));
  }
  candidate.height = height;
  return true;
}

PackedCanvas canvas_from_plan(const PackingPlan& plan) {
  PackedCanvas canvas;
  canvas.status = plan.status;
  canvas.message = plan.message;
  canvas.canvas_width = plan.canvas_width;
  canvas.canvas_height = plan.canvas_height;
  canvas.row_stride_bytes = plan.row_stride_bytes;
  canvas.plane_stride_bytes =
      static_cast<usize>(plan.row_stride_bytes) * plan.canvas_height;
  canvas.placements = plan.placements;
  canvas.area_utilization = plan.area_utilization;
  canvas.stride_utilization = plan.stride_utilization;
  return canvas;
}

void deinterleave_rgb_row(const std::uint8_t* source, std::uint8_t* red,
                          std::uint8_t* green, std::uint8_t* blue,
                          u32 width) noexcept {
#if defined(__clang__)
#pragma clang loop vectorize(enable) interleave(enable)
#endif
  for (u32 x = 0; x < width; ++x) {
    const usize source_offset = static_cast<usize>(3) * x;
    red[x] = source[source_offset];
    green[x] = source[source_offset + 1];
    blue[x] = source[source_offset + 2];
  }
}

std::vector<ImageView> views_from_owned_images(
    const std::vector<Image>& images, PackingPlan& error_plan) {
  std::vector<ImageView> views;
  views.reserve(images.size());
  for (usize index = 0; index < images.size(); ++index) {
    const Image& image = images[index];
    const u64 tight_row = rectangle_area(image.width, kRgbChannelCount);
    const u64 source_stride =
        image.source_row_stride_bytes == 0
            ? tight_row
            : static_cast<u64>(image.source_row_stride_bytes);

    if (image.width != 0 && image.height != 0) {
      if (source_stride >
          static_cast<u64>(std::numeric_limits<u64>::max()) /
              static_cast<u64>(image.height)) {
        error_plan = make_plan_error(PackStatus::IntegerOverflow,
                                     "owned image byte size overflows");
        return {};
      }
      const u64 required_bytes = source_stride * image.height;
      if (image.rgb_hwc.size() < static_cast<usize>(required_bytes)) {
        error_plan = make_plan_error(PackStatus::InvalidArgument,
                                     "owned RGB buffer is shorter than declared "
                                     "image dimensions and stride");
        error_plan.placements.push_back(Placement{
            static_cast<u32>(index), 0, 0, image.width, image.height});
        return {};
      }
    }

    views.push_back(ImageView{image.width, image.height,
                              image.rgb_hwc.data(),
                              image.source_row_stride_bytes});
  }
  return views;
}

} // namespace

const char* pack_status_name(PackStatus status) noexcept {
  switch (status) {
  case PackStatus::Ok: return "Ok";
  case PackStatus::EmptyBatch: return "EmptyBatch";
  case PackStatus::InvalidArgument: return "InvalidArgument";
  case PackStatus::NullPixelData: return "NullPixelData";
  case PackStatus::InvalidImageSize: return "InvalidImageSize";
  case PackStatus::ImageTooWide: return "ImageTooWide";
  case PackStatus::ImageTooTall: return "ImageTooTall";
  case PackStatus::CanvasHeightLimit: return "CanvasHeightLimit";
  case PackStatus::IntegerOverflow: return "IntegerOverflow";
  case PackStatus::AllocationFailed: return "AllocationFailed";
  case PackStatus::InternalError: return "InternalError";
  }
  return "Unknown";
}

PackingError::PackingError(PackStatus status, std::string message)
    : std::runtime_error(std::move(message)), status_(status) {}

PackingPlan plan_rgb_packing(const ImageView* images, usize image_count,
                            const PackingConfig& config) {
  u32 canvas_width = 0;
  u32 row_stride = 0;
  PackStatus geometry_status = PackStatus::Ok;
  std::string geometry_message;
  if (!calculate_row_stride(config, canvas_width, row_stride,
                            geometry_status, geometry_message)) {
    return make_plan_error(geometry_status, std::move(geometry_message));
  }

  if (image_count == 0) {
    return make_plan_error(PackStatus::EmptyBatch, "empty image batch",
                           canvas_width, row_stride);
  }

  std::vector<WorkItem> items;
  u64 total_area = 0;
  PackingPlan validation_error;
  if (!validate_and_prepare(images, image_count, config, canvas_width,
                           row_stride, items, total_area,
                           validation_error)) {
    return validation_error;
  }

  const u32 height_limit =
      config.max_canvas_height != 0 ? config.max_canvas_height
                                    : kUnlimitedHeight;

  std::vector<LayoutCandidate> candidates;
  candidates.reserve(36);
  for (int order_variant = 0; order_variant < 4; ++order_variant) {
    for (int fit_variant = 0; fit_variant < 3; ++fit_variant) {
      for (int split_variant = 0; split_variant < 3; ++split_variant) {
        LayoutCandidate candidate;
        if (pack_guillotine(items, canvas_width, height_limit, order_variant,
                            fit_variant, split_variant, candidate)) {
          candidates.push_back(std::move(candidate));
        }
      }
    }
  }

  if (candidates.empty()) {
    if (config.max_canvas_height != 0) {
      return make_plan_error(PackStatus::CanvasHeightLimit,
                              "batch does not fit within max_canvas_height",
                              canvas_width, row_stride);
    }
    return make_plan_error(PackStatus::InternalError,
                           "packing search produced no layout", canvas_width,
                           row_stride);
  }

  auto best = std::min_element(
      candidates.begin(), candidates.end(),
      [](const LayoutCandidate& left, const LayoutCandidate& right) {
        return left.height < right.height;
      });

  PackingPlan plan;
  plan.status = PackStatus::Ok;
  plan.canvas_width = canvas_width;
  plan.canvas_height = best->height;
  plan.row_stride_bytes = row_stride;
  plan.placements = std::move(best->placements);
  plan.area_utilization =
      static_cast<double>(total_area) /
      (static_cast<double>(canvas_width) *
       static_cast<double>(best->height));
  plan.stride_utilization =
      static_cast<double>(total_area) /
      (static_cast<double>(row_stride) * static_cast<double>(best->height));
  return plan;
}

PackingPlan plan_rgb_packing(const std::vector<ImageView>& images,
                             const PackingConfig& config) {
  return plan_rgb_packing(images.data(), images.size(), config);
}

PackingPlan plan_rgb_packing(const std::vector<Image>& images,
                             const PackingConfig& config) {
  PackingPlan conversion_error;
  std::vector<ImageView> views =
      views_from_owned_images(images, conversion_error);
  if (conversion_error.status != PackStatus::Ok) {
    conversion_error.canvas_width = config.canvas_width;
    u32 stride = 0;
    u32 width = 0;
    PackStatus status;
    std::string message;
    if (calculate_row_stride(config, width, stride, status, message)) {
      conversion_error.canvas_width = width;
      conversion_error.row_stride_bytes = stride;
    }
    return conversion_error;
  }
  return plan_rgb_packing(views.data(), views.size(), config);
}

void copy_rgb_hwc_image_to_chw(const ImageView& image,
                              const Placement& placement,
                              std::uint8_t* canvas,
                              std::uint32_t row_stride_bytes,
                              std::size_t plane_stride_bytes) noexcept {
  const u32 width = placement.width;
  const u32 height = placement.height;
  const usize source_stride =
      image.source_row_stride_bytes == 0
          ? static_cast<usize>(width) * kRgbChannelCount
          : image.source_row_stride_bytes;

  std::uint8_t* red_plane =
      canvas + static_cast<usize>(0) * plane_stride_bytes +
      static_cast<usize>(placement.y) * row_stride_bytes + placement.x;
  std::uint8_t* green_plane =
      canvas + static_cast<usize>(1) * plane_stride_bytes +
      static_cast<usize>(placement.y) * row_stride_bytes + placement.x;
  std::uint8_t* blue_plane =
      canvas + static_cast<usize>(2) * plane_stride_bytes +
      static_cast<usize>(placement.y) * row_stride_bytes + placement.x;

  const std::uint8_t* source = image.rgb_hwc;
  for (u32 row = 0; row < height; ++row) {
    const std::uint8_t* source_row =
        source + static_cast<usize>(row) * source_stride;
    std::uint8_t* red_row =
        red_plane + static_cast<usize>(row) * row_stride_bytes;
    std::uint8_t* green_row =
        green_plane + static_cast<usize>(row) * row_stride_bytes;
    std::uint8_t* blue_row =
        blue_plane + static_cast<usize>(row) * row_stride_bytes;
    deinterleave_rgb_row(source_row, red_row, green_row, blue_row, width);
  }
}

PackedCanvas pack_rgb_batch(const ImageView* images, usize image_count,
                            const PackingConfig& config) {
  PackingPlan plan = plan_rgb_packing(images, image_count, config);
  PackedCanvas canvas = canvas_from_plan(plan);

  if (!plan.successful()) return canvas;
  if (plan.status == PackStatus::EmptyBatch) return canvas;

  const u64 plane_bytes64 =
      static_cast<u64>(plan.row_stride_bytes) * plan.canvas_height;
  const u64 max_size = static_cast<u64>(
      std::numeric_limits<usize>::max());
  if (plane_bytes64 > max_size ||
      plane_bytes64 > max_size / kRgbChannelCount) {
    canvas.status = PackStatus::IntegerOverflow;
    canvas.message = "packed CHW buffer exceeds addressable size";
    canvas.chw_rgb.clear();
    canvas.plane_stride_bytes = 0;
    return canvas;
  }

  const usize plane_bytes = static_cast<usize>(plane_bytes64);
  const usize total_bytes = plane_bytes * kRgbChannelCount;
  canvas.plane_stride_bytes = plane_bytes;

  try {
    canvas.chw_rgb.assign(total_bytes, 0);
  } catch (const std::bad_alloc&) {
    canvas.status = PackStatus::AllocationFailed;
    canvas.message = "failed to allocate zero-filled packed canvas";
    canvas.plane_stride_bytes = 0;
    return canvas;
  }

  const u32 hardware_threads = std::thread::hardware_concurrency();
  u32 requested_threads = config.copy_threads == 0
                              ? hardware_threads
                              : config.copy_threads;
  if (requested_threads == 0) requested_threads = 1;
  if (hardware_threads != 0 && requested_threads > hardware_threads) {
    requested_threads = hardware_threads;
  }
  const u32 placement_count = static_cast<u32>(plan.placements.size());
  requested_threads = std::min(requested_threads, placement_count);
  if (requested_threads == 0) requested_threads = 1;

  auto copy_range = [&](usize begin, usize end) {
    for (usize placement_index = begin; placement_index < end;
         ++placement_index) {
      const Placement& placement = plan.placements[placement_index];
      const ImageView& image = images[placement.image_index];
      copy_rgb_hwc_image_to_chw(image, placement,
                                canvas.chw_rgb.data(),
                                plan.row_stride_bytes, plane_bytes);
    }
  };

  if (requested_threads <= 1) {
    copy_range(0, plan.placements.size());
  } else {
    std::vector<std::thread> workers;
    workers.reserve(requested_threads - 1);
    const usize chunk_size =
        (plan.placements.size() + requested_threads - 1) /
        requested_threads;
    bool thread_creation_failed = false;
    try {
      for (u32 worker = 0; worker < requested_threads; ++worker) {
        const usize begin = std::min<usize>(
            static_cast<usize>(worker) * chunk_size,
            plan.placements.size());
        const usize end = std::min<usize>(
            static_cast<usize>(begin) + chunk_size,
            plan.placements.size());
        if (begin >= end) continue;
        workers.emplace_back(copy_range, begin, end);
      }
    } catch (const std::system_error&) {
      thread_creation_failed = true;
    }

    if (thread_creation_failed) {
      for (std::thread& worker : workers) {
        if (worker.joinable()) worker.join();
      }
      copy_range(0, plan.placements.size());
    } else {
      for (std::thread& worker : workers) {
        if (worker.joinable()) worker.join();
      }
    }
  }

  canvas.status = PackStatus::Ok;
  canvas.message.clear();
  return canvas;
}

PackedCanvas pack_rgb_batch(const std::vector<ImageView>& images,
                           const PackingConfig& config) {
  return pack_rgb_batch(images.data(), images.size(), config);
}

PackedCanvas pack_rgb_batch(const std::vector<Image>& images,
                           const PackingConfig& config) {
  PackingPlan conversion_error;
  std::vector<ImageView> views =
      views_from_owned_images(images, conversion_error);
  if (conversion_error.status != PackStatus::Ok) {
    PackedCanvas canvas = canvas_from_plan(conversion_error);
    u32 width = 0;
    u32 stride = 0;
    PackStatus status;
    std::string message;
    if (calculate_row_stride(config, width, stride, status, message)) {
      canvas.canvas_width = width;
      canvas.row_stride_bytes = stride;
    }
    return canvas;
  }
  return pack_rgb_batch(views.data(), views.size(), config);
}

PackedCanvas pack_rgb_batch_or_throw(const ImageView* images, usize image_count,
                                     const PackingConfig& config) {
  PackedCanvas canvas = pack_rgb_batch(images, image_count, config);
  if (!canvas.successful()) {
    throw PackingError(canvas.status, canvas.message);
  }
  return canvas;
}

PackedCanvas pack_rgb_batch_or_throw(const std::vector<ImageView>& images,
                                     const PackingConfig& config) {
  return pack_rgb_batch_or_throw(images.data(), images.size(), config);
}

PackedCanvas pack_rgb_batch_or_throw(const std::vector<Image>& images,
                                     const PackingConfig& config) {
  PackedCanvas canvas = pack_rgb_batch(images, config);
  if (!canvas.successful()) {
    throw PackingError(canvas.status, canvas.message);
  }
  return canvas;
}

} // namespace gsb::image_packing
