#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace mig {

/// Number of physical memory/compute slices on a standard A100-80GB or H100
/// MIG-capable GPU.
inline constexpr std::uint8_t kSliceCount = static_cast<std::uint8_t>(7);

/// Bits 0..6 correspond to slices 0..6.
inline constexpr std::uint8_t kAllSliceMask = static_cast<std::uint8_t>(0x7F);

using SliceMask = std::uint8_t;
using GiId = std::uint32_t;
using CiId = std::uint32_t;

inline constexpr GiId kInvalidGiId = static_cast<GiId>(0);
inline constexpr CiId kInvalidCiId = static_cast<CiId>(0);

/// The six MIG profiles relevant to a standard 7-slice GPU.
enum class ProfileId : std::uint8_t {
  G7_80GB = 0,
  G4_40GB,
  G3_40GB,
  G2_20GB,
  G1_10GB,
  G1_10GB_ME
};

struct ProfileSpec {
  ProfileId id;
  const char* name;
  std::uint8_t slice_count;
  std::uint16_t memory_gb;
  bool media_engine;
  std::uint8_t max_compute_instances;
};

inline constexpr std::array<ProfileSpec, 6> kProfileTable{{
    {ProfileId::G7_80GB, "7g.80gb", static_cast<std::uint8_t>(7),
     static_cast<std::uint16_t>(80), false, static_cast<std::uint8_t>(7)},
    {ProfileId::G4_40GB, "4g.40gb", static_cast<std::uint8_t>(4),
     static_cast<std::uint16_t>(40), false, static_cast<std::uint8_t>(4)},
    {ProfileId::G3_40GB, "3g.40gb", static_cast<std::uint8_t>(3),
     static_cast<std::uint16_t>(40), false, static_cast<std::uint8_t>(3)},
    {ProfileId::G2_20GB, "2g.20gb", static_cast<std::uint8_t>(2),
     static_cast<std::uint16_t>(20), false, static_cast<std::uint8_t>(2)},
    {ProfileId::G1_10GB, "1g.10gb", static_cast<std::uint8_t>(1),
     static_cast<std::uint16_t>(10), false, static_cast<std::uint8_t>(1)},
    {ProfileId::G1_10GB_ME, "1g.10gb+me", static_cast<std::uint8_t>(1),
     static_cast<std::uint16_t>(10), true, static_cast<std::uint8_t>(1)},
}};

[[nodiscard]] inline bool is_known_profile(ProfileId id) noexcept {
  return static_cast<std::size_t>(id) < kProfileTable.size();
}

/// Precondition: is_known_profile(id) is true.
[[nodiscard]] inline const ProfileSpec& profile_spec(ProfileId id) noexcept {
  const std::size_t index = static_cast<std::size_t>(id);
  if (index >= kProfileTable.size()) {
    return kProfileTable[0];
  }
  return kProfileTable[index];
}

[[nodiscard]] inline constexpr std::uint8_t make_start_bit(
    std::uint8_t start) noexcept {
  if (start >= 32U) {
    return static_cast<std::uint8_t>(0);
  }
  return static_cast<std::uint8_t>(1U << static_cast<unsigned int>(start));
}

/// Returns the contiguous slice mask for [start, start + width), or zero when
/// the interval is empty or leaves the 7-slice physical range.
[[nodiscard]] inline constexpr SliceMask make_slice_mask(
    std::uint8_t start, std::uint8_t width) noexcept {
  if (width == 0U || width > kSliceCount || start >= kSliceCount) {
    return static_cast<SliceMask>(0);
  }
  const std::uint32_t end =
      static_cast<std::uint32_t>(start) + static_cast<std::uint32_t>(width);
  if (end > static_cast<std::uint32_t>(kSliceCount)) {
    return static_cast<SliceMask>(0);
  }
  const std::uint32_t bits =
      ((static_cast<std::uint32_t>(1) << width) - 1U) << start;
  return static_cast<SliceMask>(
      bits & static_cast<std::uint32_t>(kAllSliceMask));
}

[[nodiscard]] inline SliceMask profile_slice_mask(
    ProfileId id, std::uint8_t start) noexcept {
  if (!is_known_profile(id)) {
    return static_cast<SliceMask>(0);
  }
  return make_slice_mask(start, profile_spec(id).slice_count);
}

/// Hardware policy knobs.
///
/// media_engine_start_mask is the set of physical offsets where the single
/// media engine may live. The default models the standard A100-80GB/H100
/// layout (offset 0). A board with a different media-engine location can set
/// another bit.
///
/// strict_slice3_crossbar models boards where a 1g instance using the
/// crossbar-bridge slice 3 is mutually exclusive with 4g/3g instances even
/// when their memory-slice masks would otherwise be disjoint.
struct HardwareConfig {
  std::uint8_t media_engine_start_mask = static_cast<std::uint8_t>(0x01);
  bool strict_slice3_crossbar = false;
};

/// Base legal starts before media-engine and dynamic conflict filtering.
[[nodiscard]] inline constexpr std::uint8_t base_legal_start_mask(
    ProfileId id) noexcept {
  switch (id) {
    case ProfileId::G7_80GB:
      return static_cast<std::uint8_t>(0x01);  // [0..6] only at 0
    case ProfileId::G4_40GB:
      return static_cast<std::uint8_t>(0x01);  // [0..3] only at 0
    case ProfileId::G3_40GB:
      return static_cast<std::uint8_t>(0x11);  // [0..2] or [4..6]
    case ProfileId::G2_20GB:
      return static_cast<std::uint8_t>(0x15);  // [0..1], [2..3], [4..5]
    case ProfileId::G1_10GB:
      return static_cast<std::uint8_t>(0x7F);  // any single slice
    case ProfileId::G1_10GB_ME:
      return static_cast<std::uint8_t>(0x7F);  // filtered by hardware slot
  }
  return static_cast<std::uint8_t>(0);
}

[[nodiscard]] inline std::uint8_t legal_start_mask(
    ProfileId id, const HardwareConfig& config) noexcept {
  if (!is_known_profile(id)) {
    return static_cast<std::uint8_t>(0);
  }
  std::uint8_t mask = base_legal_start_mask(id);
  if (id == ProfileId::G1_10GB_ME) {
    mask = static_cast<std::uint8_t>(mask & config.media_engine_start_mask);
  }
  return mask;
}

[[nodiscard]] inline bool is_legal_start(
    ProfileId id, std::uint8_t start,
    const HardwareConfig& config = HardwareConfig{}) noexcept {
  if (!is_known_profile(id) || start >= kSliceCount) {
    return false;
  }
  return (legal_start_mask(id, config) & make_start_bit(start)) != 0U;
}

enum class StatusCode : std::uint8_t {
  Ok = 0,
  UnknownProfile,
  IllegalStart,
  SliceMaskOverflow,
  Overlap,
  CrossbarConflict,
  MediaEngineUnavailable,
  GiNotFound,
  DuplicateGi,
  ComputeInstanceNotFound,
  DuplicateComputeInstance,
  InvalidComputeSlice,
  ComputeInstanceLimit,
  ComputeSliceOverflow,
  ImmovableGi,
  InvalidState,
  StalePlan,
  Infeasible,
  EmptyCluster,
  CapacityExceeded
};

struct Status {
  StatusCode code = StatusCode::Ok;
  const char* message = "";

  [[nodiscard]] bool ok() const noexcept { return code == StatusCode::Ok; }
  explicit operator bool() const noexcept { return ok(); }
};

[[nodiscard]] inline Status success() noexcept {
  return Status{StatusCode::Ok, "ok"};
}

[[nodiscard]] inline Status failure(StatusCode code,
                                    const char* message) noexcept {
  return Status{code, message};
}

struct ComputeInstance {
  CiId id = kInvalidCiId;
  std::uint8_t compute_slices = 0;
};

struct Gi {
  GiId id = kInvalidGiId;
  ProfileId profile = ProfileId::G1_10GB;
  std::uint8_t start = 0;
  bool migratable = false;
  bool active = false;
  std::vector<ComputeInstance> cis;

  /// A GI may be moved only when it is idle and explicitly migratable.
  [[nodiscard]] bool movable() const noexcept { return migratable && !active; }

  [[nodiscard]] SliceMask slice_mask() const noexcept {
    return profile_slice_mask(profile, start);
  }

  [[nodiscard]] std::uint8_t compute_slice_capacity() const noexcept {
    return is_known_profile(profile) ? profile_spec(profile).slice_count
                                     : static_cast<std::uint8_t>(0);
  }

  [[nodiscard]] std::uint8_t compute_instance_count() const noexcept {
    if (cis.size() > static_cast<std::size_t>(255)) {
      return static_cast<std::uint8_t>(255);
    }
    return static_cast<std::uint8_t>(cis.size());
  }

  [[nodiscard]] std::uint8_t compute_slices_used() const noexcept {
    std::uint16_t total = 0;
    for (const ComputeInstance& ci : cis) {
      total = static_cast<std::uint16_t>(total + ci.compute_slices);
    }
    if (total > static_cast<std::uint16_t>(255)) {
      return static_cast<std::uint8_t>(255);
    }
    return static_cast<std::uint8_t>(total);
  }
};

struct Placement {
  std::size_t gpu_index = 0;
  std::uint8_t start = 0;

  [[nodiscard]] bool operator==(const Placement& other) const noexcept {
    return gpu_index == other.gpu_index && start == other.start;
  }

  [[nodiscard]] bool operator!=(const Placement& other) const noexcept {
    return !(*this == other);
  }
};

}  // namespace mig
