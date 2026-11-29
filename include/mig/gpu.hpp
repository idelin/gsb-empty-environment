#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

#include "placement.hpp"
#include "types.hpp"

namespace mig {

struct AllocationResult {
  bool ok = false;
  GiId id = kInvalidGiId;
  Status status{};
};

class Gpu {
 public:
  Gpu() = default;

  explicit Gpu(HardwareConfig config) noexcept : config_(config) {}

  Gpu(std::uint32_t id, HardwareConfig config = HardwareConfig{}) noexcept
      : id_(id), config_(config) {}

  Gpu(std::uint32_t id, HardwareConfig config, std::vector<Gi> gis)
      : id_(id), config_(config), gis_(std::move(gis)) {}

  [[nodiscard]] std::uint32_t id() const noexcept { return id_; }
  void set_id(std::uint32_t id) noexcept { id_ = id; }

  [[nodiscard]] const HardwareConfig& config() const noexcept {
    return config_;
  }

  [[nodiscard]] const std::vector<Gi>& gis() const noexcept { return gis_; }

  [[nodiscard]] const Gi* find(GiId id) const noexcept {
    for (const Gi& gi : gis_) {
      if (gi.id == id) {
        return &gi;
      }
    }
    return nullptr;
  }

  [[nodiscard]] SliceMask occupied_mask() const noexcept {
    return detail::occupied_mask(gis_);
  }

  [[nodiscard]] SliceMask free_mask() const noexcept {
    return static_cast<SliceMask>(
        static_cast<SliceMask>(~occupied_mask()) & kAllSliceMask);
  }

  [[nodiscard]] bool can_place(ProfileId profile,
                               std::uint8_t start) const noexcept {
    return detail::can_place_in(gis_, config_, profile, start);
  }

  [[nodiscard]] bool can_place_against(const std::vector<Gi>& gis,
                                       ProfileId profile,
                                       std::uint8_t start) const noexcept {
    return detail::can_place_in(gis, config_, profile, start);
  }

  [[nodiscard]] Capability capability() const noexcept {
    return detail::capability_of(gis_, config_);
  }

  [[nodiscard]] std::vector<std::uint8_t> legal_starts_for(
      ProfileId profile) const {
    // Hardware-legal starts only; current occupancy is not considered.
    return legal_starts(profile, config_);
  }

  AllocationResult allocate(ProfileId profile, std::uint8_t start,
                            bool migratable = false, bool active = false,
                            GiId requested_id = kInvalidGiId) {
    if (!is_known_profile(profile)) {
      return AllocationResult{
          false, kInvalidGiId,
          failure(StatusCode::UnknownProfile, "unknown MIG profile")};
    }
    if (!is_legal_start(profile, start, config_)) {
      if (profile == ProfileId::G1_10GB_ME &&
          (config_.media_engine_start_mask & make_start_bit(start)) == 0U) {
        return AllocationResult{
            false, kInvalidGiId,
            failure(StatusCode::MediaEngineUnavailable,
                    "media engine is not present at this offset")};
      }
      return AllocationResult{
          false, kInvalidGiId,
          failure(StatusCode::IllegalStart,
                  "profile is not hardware-aligned at this start offset")};
    }

    const SliceMask mask = placement_mask(profile, start);
    if (mask == 0U) {
      return AllocationResult{
          false, kInvalidGiId,
          failure(StatusCode::SliceMaskOverflow,
                  "placement leaves the 7-slice physical range")};
    }

    for (const Gi& gi : gis_) {
      if (profile == ProfileId::G1_10GB_ME &&
          gi.profile == ProfileId::G1_10GB_ME) {
        return AllocationResult{
            false, kInvalidGiId,
            failure(StatusCode::MediaEngineUnavailable,
                    "the GPU media engine is already assigned")};
      }
      if ((mask & placement_mask(gi.profile, gi.start)) != 0U) {
        return AllocationResult{
            false, kInvalidGiId,
            failure(StatusCode::Overlap,
                    "placement overlaps an existing GPU instance")};
      }
      if (crossbar_conflict(profile, start, gi.profile, gi.start, config_)) {
        return AllocationResult{
            false, kInvalidGiId,
            failure(StatusCode::CrossbarConflict,
                    "placement violates the crossbar bridge-slice rule")};
      }
    }

    GiId id = requested_id;
    if (id == kInvalidGiId) {
      id = next_id_ == kInvalidGiId ? static_cast<GiId>(1) : next_id_;
      while (find(id) != nullptr) {
        if (id == std::numeric_limits<GiId>::max()) {
          return AllocationResult{
              false, kInvalidGiId,
              failure(StatusCode::CapacityExceeded,
                      "no free GPU-instance identifier")};
        }
        ++id;
      }
    } else if (find(id) != nullptr) {
      return AllocationResult{
          false, kInvalidGiId,
          failure(StatusCode::DuplicateGi,
                  "requested GPU-instance identifier already exists")};
    }

    if (id >= next_id_) {
      if (id == std::numeric_limits<GiId>::max()) {
        next_id_ = kInvalidGiId;
      } else {
        next_id_ = static_cast<GiId>(id + 1U);
      }
    }

    Gi gi;
    gi.id = id;
    gi.profile = profile;
    gi.start = start;
    gi.migratable = migratable;
    gi.active = active;
    gis_.push_back(std::move(gi));
    return AllocationResult{true, id, success()};
  }

  Status release(GiId id) {
    const auto it =
        std::find_if(gis_.begin(), gis_.end(),
                     [id](const Gi& gi) { return gi.id == id; });
    if (it == gis_.end()) {
      return failure(StatusCode::GiNotFound,
                     "GPU instance identifier was not found");
    }
    gis_.erase(it);
    return success();
  }

  Status add_compute_instance(GiId gi_id, CiId ci_id,
                              std::uint8_t compute_slices) {
    Gi* gi = find_mutable(gi_id);
    if (gi == nullptr) {
      return failure(StatusCode::GiNotFound,
                     "GPU instance identifier was not found");
    }
    if (!is_known_profile(gi->profile)) {
      return failure(StatusCode::UnknownProfile, "unknown MIG profile");
    }
    if (compute_slices == 0U) {
      return failure(StatusCode::InvalidComputeSlice,
                     "a compute instance needs at least one SM slice");
    }
    for (const ComputeInstance& ci : gi->cis) {
      if (ci.id == ci_id) {
        return failure(StatusCode::DuplicateComputeInstance,
                       "compute-instance identifier already exists");
      }
    }
    const ProfileSpec& spec = profile_spec(gi->profile);
    if (gi->compute_instance_count() >= spec.max_compute_instances) {
      return failure(StatusCode::ComputeInstanceLimit,
                     "GI compute-instance count limit reached");
    }
    const std::uint16_t requested =
        static_cast<std::uint16_t>(gi->compute_slices_used()) +
        static_cast<std::uint16_t>(compute_slices);
    if (requested > static_cast<std::uint16_t>(spec.slice_count)) {
      return failure(StatusCode::ComputeSliceOverflow,
                     "GI SM-slice capacity would be exceeded");
    }
    gi->cis.push_back(ComputeInstance{ci_id, compute_slices});
    return success();
  }

  Status remove_compute_instance(GiId gi_id, CiId ci_id) {
    Gi* gi = find_mutable(gi_id);
    if (gi == nullptr) {
      return failure(StatusCode::GiNotFound,
                     "GPU instance identifier was not found");
    }
    const auto it =
        std::find_if(gi->cis.begin(), gi->cis.end(),
                     [ci_id](const ComputeInstance& ci) {
                       return ci.id == ci_id;
                     });
    if (it == gi->cis.end()) {
      return failure(StatusCode::ComputeInstanceNotFound,
                     "compute-instance identifier was not found");
    }
    gi->cis.erase(it);
    return success();
  }

  [[nodiscard]] Status validate() const {
    std::size_t media_engine_count = 0;
    for (std::size_t i = 0; i < gis_.size(); ++i) {
      const Gi& gi = gis_[i];
      if (gi.id == kInvalidGiId) {
        return failure(StatusCode::InvalidState,
                       "GPU-instance id 0 is reserved");
      }
      if (!is_known_profile(gi.profile)) {
        return failure(StatusCode::UnknownProfile, "unknown MIG profile");
      }
      if (gi.start >= kSliceCount) {
        return failure(StatusCode::IllegalStart,
                       "start offset is outside the 7-slice range");
      }
      if (!is_legal_start(gi.profile, gi.start, config_)) {
        return failure(StatusCode::IllegalStart,
                       "GI is not hardware-aligned at its start offset");
      }
      const SliceMask mask = placement_mask(gi.profile, gi.start);
      if (mask == 0U) {
        return failure(StatusCode::SliceMaskOverflow,
                       "GI slice mask leaves the physical range");
      }
      if (gi.profile == ProfileId::G1_10GB_ME) {
        ++media_engine_count;
        if (media_engine_count > 1U) {
          return failure(StatusCode::MediaEngineUnavailable,
                         "more than one GI claims the media engine");
        }
      }
      for (std::size_t j = 0; j < i; ++j) {
        const Gi& other = gis_[j];
        if (gi.id == other.id) {
          return failure(StatusCode::DuplicateGi,
                         "duplicate GPU-instance identifier");
        }
        if ((mask & placement_mask(other.profile, other.start)) != 0U) {
          return failure(StatusCode::Overlap,
                         "GPU instances overlap on a physical slice");
        }
        if (crossbar_conflict(gi.profile, gi.start, other.profile,
                              other.start, config_)) {
          return failure(StatusCode::CrossbarConflict,
                         "GPU instances violate the crossbar rule");
        }
      }

      const ProfileSpec& spec = profile_spec(gi.profile);
      if (gi.cis.size() > static_cast<std::size_t>(
                              spec.max_compute_instances)) {
        return failure(StatusCode::ComputeInstanceLimit,
                       "GI compute-instance count limit exceeded");
      }
      std::uint16_t used = 0;
      for (std::size_t a = 0; a < gi.cis.size(); ++a) {
        const ComputeInstance& ci = gi.cis[a];
        if (ci.compute_slices == 0U) {
          return failure(StatusCode::InvalidComputeSlice,
                         "compute instance has zero SM slices");
        }
        for (std::size_t b = 0; b < a; ++b) {
          if (gi.cis[b].id == ci.id) {
            return failure(StatusCode::DuplicateComputeInstance,
                           "duplicate compute-instance identifier");
          }
        }
        used = static_cast<std::uint16_t>(
            used + static_cast<std::uint16_t>(ci.compute_slices));
        if (used > static_cast<std::uint16_t>(spec.slice_count)) {
          return failure(StatusCode::ComputeSliceOverflow,
                         "GI SM-slice capacity exceeded");
        }
      }
    }
    return success();
  }

 private:
  [[nodiscard]] Gi* find_mutable(GiId id) noexcept {
    for (Gi& gi : gis_) {
      if (gi.id == id) {
        return &gi;
      }
    }
    return nullptr;
  }

  std::uint32_t id_ = 0;
  HardwareConfig config_{};
  std::vector<Gi> gis_;
  GiId next_id_ = static_cast<GiId>(1);
};

}  // namespace mig
