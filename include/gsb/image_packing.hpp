#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace gsb::image_packing {

inline constexpr std::uint32_t kRgbChannelCount = 3;
inline constexpr std::uint32_t kDefaultRowAlignmentBytes = 64;

enum class PackStatus : std::uint8_t {
  Ok = 0,
  EmptyBatch,
  InvalidArgument,
  NullPixelData,
  InvalidImageSize,
  ImageTooWide,
  ImageTooTall,
  CanvasHeightLimit,
  IntegerOverflow,
  AllocationFailed,
  InternalError
};

const char* pack_status_name(PackStatus status) noexcept;

struct PackingConfig {
  std::uint32_t canvas_width = 1024;
  std::uint32_t row_alignment_bytes = kDefaultRowAlignmentBytes;
  std::uint32_t max_canvas_height = 0;
  std::uint32_t copy_threads = 0;
};

struct ImageView {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  const std::uint8_t* rgb_hwc = nullptr;
  std::size_t source_row_stride_bytes = 0;
};

struct Image {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::vector<std::uint8_t> rgb_hwc;
  std::size_t source_row_stride_bytes = 0;
};

struct Placement {
  std::uint32_t image_index = 0;
  std::uint32_t x = 0;
  std::uint32_t y = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
};

struct PackingPlan {
  PackStatus status = PackStatus::Ok;
  std::string message;
  std::uint32_t canvas_width = 0;
  std::uint32_t canvas_height = 0;
  std::uint32_t row_stride_bytes = 0;
  std::vector<Placement> placements;
  double area_utilization = 0.0;
  double stride_utilization = 0.0;

  bool successful() const noexcept {
    return status == PackStatus::Ok || status == PackStatus::EmptyBatch;
  }
};

struct PackedCanvas {
  PackStatus status = PackStatus::Ok;
  std::string message;
  std::uint32_t canvas_width = 0;
  std::uint32_t canvas_height = 0;
  std::uint32_t row_stride_bytes = 0;
  std::size_t plane_stride_bytes = 0;
  std::vector<std::uint8_t> chw_rgb;
  std::vector<Placement> placements;
  double area_utilization = 0.0;
  double stride_utilization = 0.0;

  bool successful() const noexcept {
    return status == PackStatus::Ok || status == PackStatus::EmptyBatch;
  }

  const std::uint8_t* channel_data(std::uint32_t channel) const noexcept {
    return chw_rgb.data() + static_cast<std::size_t>(channel) * plane_stride_bytes;
  }

  std::uint8_t* channel_data(std::uint32_t channel) noexcept {
    return chw_rgb.data() + static_cast<std::size_t>(channel) * plane_stride_bytes;
  }
};

class PackingError : public std::runtime_error {
public:
  PackingError(PackStatus status, std::string message);

  PackStatus status() const noexcept { return status_; }

private:
  PackStatus status_;
};

PackingPlan plan_rgb_packing(const ImageView* images, std::size_t image_count,
                             const PackingConfig& config = {});

PackingPlan plan_rgb_packing(const std::vector<ImageView>& images,
                             const PackingConfig& config = {});

PackingPlan plan_rgb_packing(const std::vector<Image>& images,
                             const PackingConfig& config = {});

PackedCanvas pack_rgb_batch(const ImageView* images, std::size_t image_count,
                            const PackingConfig& config = {});

PackedCanvas pack_rgb_batch(const std::vector<ImageView>& images,
                           const PackingConfig& config = {});

PackedCanvas pack_rgb_batch(const std::vector<Image>& images,
                           const PackingConfig& config = {});

PackedCanvas pack_rgb_batch_or_throw(const ImageView* images, std::size_t image_count,
                                     const PackingConfig& config = {});

PackedCanvas pack_rgb_batch_or_throw(const std::vector<ImageView>& images,
                                     const PackingConfig& config = {});

PackedCanvas pack_rgb_batch_or_throw(const std::vector<Image>& images,
                                     const PackingConfig& config = {});

void copy_rgb_hwc_image_to_chw(const ImageView& image, const Placement& placement,
                              std::uint8_t* canvas, std::uint32_t row_stride_bytes,
                              std::size_t plane_stride_bytes) noexcept;

} // namespace gsb::image_packing
