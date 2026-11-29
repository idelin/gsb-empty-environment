#pragma once

#include <cstdint>
#include <limits>
#include <vector>

#include "types.hpp"

namespace mig {

[[nodiscard]] inline SliceMask placement_mask(ProfileId profile,
                                              std::uint8_t start) noexcept {
  return profile_slice_mask(profile, start);
}

/// True when two placements trigger the optional crossbar bridge-slice
/// exclusion. Memory-mask overlap is checked separately.
[[nodiscard]] inline bool crossbar_conflict(
    ProfileId first, std::uint8_t first_start, ProfileId second,
    std::uint8_t second_start, const HardwareConfig& config) noexcept {
  if (!config.strict_slice3_crossbar) {
    return false;
  }
  const bool first_is_g1 =
      first == ProfileId::G1_10GB || first == ProfileId::G1_10GB_ME;
  const bool second_is_g1 =
      second == ProfileId::G1_10GB || second == ProfileId::G1_10GB_ME;
  const bool first_is_large =
      first == ProfileId::G4_40GB || first == ProfileId::G3_40GB;
  const bool second_is_large =
      second == ProfileId::G4_40GB || second == ProfileId::G3_40GB;
  const bool first_bridge = first_is_g1 && first_start == 3U;
  const bool second_bridge = second_is_g1 && second_start == 3U;
  return (first_bridge && second_is_large) ||
         (second_bridge && first_is_large);
}

[[nodiscard]] inline std::vector<std::uint8_t> legal_starts(
    ProfileId profile, const HardwareConfig& config = HardwareConfig{}) {
  std::vector<std::uint8_t> starts;
  if (!is_known_profile(profile)) {
    return starts;
  }
  for (std::uint8_t start = 0; start < kSliceCount; ++start) {
    if (is_legal_start(profile, start, config)) {
      starts.push_back(start);
    }
  }
  return starts;
}

[[nodiscard]] inline bool is_legal_placement(
    ProfileId profile, std::uint8_t start,
    const HardwareConfig& config = HardwareConfig{}) noexcept {
  return is_legal_start(profile, start, config);
}

/// Default weights used by the fragmentation cost model. A 4g loss dominates
/// everything else because 4g has exactly one legal home (offset 0). The
/// 1g+me media-engine slot is the next most scarce resource.
struct FragmentationPolicy {
  int weight_4g = 10000;
  int weight_3g = 1000;
  int weight_2g = 100;
  int weight_1g_me = 5000;
};

struct Capability {
  std::uint8_t g4 = 0;
  std::uint8_t g3 = 0;
  std::uint8_t g2 = 0;
  std::uint8_t g1me = 0;
  std::uint8_t g1 = 0;
  std::uint8_t free_slices = 0;

  [[nodiscard]] int weighted() const noexcept {
    return weighted(FragmentationPolicy{});
  }

  [[nodiscard]] int weighted(
      const FragmentationPolicy& policy) const noexcept {
    return static_cast<int>(g4) * policy.weight_4g +
           static_cast<int>(g3) * policy.weight_3g +
           static_cast<int>(g2) * policy.weight_2g +
           static_cast<int>(g1me) * policy.weight_1g_me;
  }
};

namespace detail {

[[nodiscard]] inline std::uint8_t count_bits(std::uint8_t value) noexcept {
  std::uint8_t count = 0;
  while (value != 0U) {
    value = static_cast<std::uint8_t>(value &
                                      static_cast<std::uint8_t>(value - 1U));
    count = static_cast<std::uint8_t>(count + 1U);
  }
  return count;
}

[[nodiscard]] inline SliceMask occupied_mask(
    const std::vector<Gi>& gis) noexcept {
  SliceMask mask = 0;
  for (const Gi& gi : gis) {
    mask = static_cast<SliceMask>(mask | placement_mask(gi.profile, gi.start));
  }
  return mask;
}

/// Checks the full hardware placement rule: legal start, slice mask, pairwise
/// non-overlap, optional crossbar exclusion, and the single media-engine
/// resource.
[[nodiscard]] inline bool can_place_in(const std::vector<Gi>& gis,
                                       const HardwareConfig& config,
                                       ProfileId profile,
                                       std::uint8_t start) noexcept {
  if (!is_known_profile(profile)) {
    return false;
  }
  if (!is_legal_start(profile, start, config)) {
    return false;
  }
  const SliceMask mask = placement_mask(profile, start);
  if (mask == 0U) {
    return false;
  }

  bool media_engine_used = false;
  for (const Gi& gi : gis) {
    if (gi.profile == ProfileId::G1_10GB_ME) {
      media_engine_used = true;
    }
    if ((mask & placement_mask(gi.profile, gi.start)) != 0U) {
      return false;
    }
    if (crossbar_conflict(profile, start, gi.profile, gi.start, config)) {
      return false;
    }
  }
  if (profile == ProfileId::G1_10GB_ME && media_engine_used) {
    return false;
  }
  return true;
}

[[nodiscard]] inline Capability capability_of(
    const std::vector<Gi>& gis, const HardwareConfig& config) noexcept {
  Capability capability;
  const auto scan = [&](ProfileId profile, std::uint8_t& counter) {
    const std::uint8_t starts = legal_start_mask(profile, config);
    for (std::uint8_t start = 0; start < kSliceCount; ++start) {
      if ((starts & make_start_bit(start)) != 0U &&
          can_place_in(gis, config, profile, start)) {
        counter = static_cast<std::uint8_t>(counter + 1U);
      }
    }
  };

  scan(ProfileId::G4_40GB, capability.g4);
  scan(ProfileId::G3_40GB, capability.g3);
  scan(ProfileId::G2_20GB, capability.g2);
  scan(ProfileId::G1_10GB_ME, capability.g1me);
  scan(ProfileId::G1_10GB, capability.g1);
  if (capability.g1me > 1U) {
    capability.g1me = 1U;
  }

  capability.free_slices = static_cast<std::uint8_t>(
      kSliceCount - count_bits(occupied_mask(gis)));
  return capability;
}

[[nodiscard]] inline Capability capability_with_extra(
    const std::vector<Gi>& gis, const HardwareConfig& config,
    ProfileId profile, std::uint8_t start) {
  std::vector<Gi> with_extra = gis;
  Gi extra;
  extra.id = std::numeric_limits<GiId>::max();
  extra.profile = profile;
  extra.start = start;
  extra.migratable = false;
  extra.active = false;
  with_extra.push_back(extra);
  return capability_of(with_extra, config);
}

}  // namespace detail

}  // namespace mig
