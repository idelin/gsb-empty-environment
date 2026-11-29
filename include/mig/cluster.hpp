#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "gpu.hpp"
#include "placement.hpp"
#include "types.hpp"

namespace mig {

struct PlacementDecision {
  bool found = false;
  std::size_t gpu_index = 0;
  std::uint8_t start = 0;
  int damage = 0;
  int remaining_score = 0;
  Capability before{};
  Capability after{};
  Status status{};
};

struct ClusterPlacementResult {
  bool ok = false;
  std::size_t gpu_index = 0;
  GiId gi_id = kInvalidGiId;
  std::uint8_t start = 0;
  int damage = 0;
  Status status{};
};

class Cluster;

[[nodiscard]] PlacementDecision choose_placement(
    const Cluster& cluster, ProfileId profile,
    const FragmentationPolicy& policy = FragmentationPolicy{});

class Cluster {
 public:
  Cluster() = default;

  explicit Cluster(std::vector<Gpu> gpus) : gpus_(std::move(gpus)) {}

  [[nodiscard]] static Cluster uniform(
      std::size_t gpu_count, HardwareConfig config = HardwareConfig{}) {
    std::vector<Gpu> gpus;
    gpus.reserve(gpu_count);
    for (std::size_t i = 0; i < gpu_count; ++i) {
      gpus.emplace_back(static_cast<std::uint32_t>(i), config);
    }
    return Cluster(std::move(gpus));
  }

  [[nodiscard]] std::size_t gpu_count() const noexcept { return gpus_.size(); }

  [[nodiscard]] Gpu& gpu(std::size_t index) noexcept { return gpus_[index]; }

  [[nodiscard]] const Gpu& gpu(std::size_t index) const noexcept {
    return gpus_[index];
  }

  [[nodiscard]] std::vector<Gpu>& gpus() noexcept { return gpus_; }

  [[nodiscard]] const std::vector<Gpu>& gpus() const noexcept { return gpus_; }

  [[nodiscard]] Status validate() const {
    for (const Gpu& gpu_state : gpus_) {
      const Status status = gpu_state.validate();
      if (!status.ok()) {
        return status;
      }
    }
    return success();
  }

  /// Fragmentation-aware placement. The primary cost is the loss of future
  /// 4g/3g/2g/1g+me capability, so a 1g request naturally selects offset 6
  /// and avoids consuming the offset-0 4g/media-engine home.
  [[nodiscard]] ClusterPlacementResult place(
      ProfileId profile, bool migratable = false, bool active = false,
      const FragmentationPolicy& policy = FragmentationPolicy{}) {
    const PlacementDecision decision = choose_placement(*this, profile, policy);
    if (!decision.found) {
      ClusterPlacementResult result;
      result.status = decision.status;
      return result;
    }
    const AllocationResult allocation =
        gpus_[decision.gpu_index].allocate(profile, decision.start, migratable,
                                           active);
    ClusterPlacementResult result;
    result.ok = allocation.ok;
    result.gpu_index = decision.gpu_index;
    result.gi_id = allocation.id;
    result.start = decision.start;
    result.damage = decision.damage;
    result.status = allocation.status;
    return result;
  }

 private:
  std::vector<Gpu> gpus_;
};

[[nodiscard]] inline bool better_placement_candidate(
    int damage, int remaining_score, std::uint8_t g1me_after,
    std::uint8_t start, std::size_t gpu_index, const PlacementDecision& best) {
  if (damage != best.damage) {
    return damage < best.damage;
  }
  if (remaining_score != best.remaining_score) {
    return remaining_score > best.remaining_score;
  }
  if (g1me_after != best.after.g1me) {
    return g1me_after > best.after.g1me;
  }
  if (start != best.start) {
    return start > best.start;
  }
  return gpu_index < best.gpu_index;
}

[[nodiscard]] inline PlacementDecision choose_placement(
    const Cluster& cluster, ProfileId profile,
    const FragmentationPolicy& policy) {
  PlacementDecision best;
  if (!is_known_profile(profile)) {
    best.status = failure(StatusCode::UnknownProfile, "unknown MIG profile");
    return best;
  }

  bool have_candidate = false;
  for (std::size_t gpu_index = 0; gpu_index < cluster.gpu_count();
       ++gpu_index) {
    const Gpu& gpu_state = cluster.gpu(gpu_index);
    const Capability before = gpu_state.capability();
    const int before_score = before.weighted(policy);
    for (std::uint8_t start = 0; start < kSliceCount; ++start) {
      if (!gpu_state.can_place(profile, start)) {
        continue;
      }
      const Capability after = detail::capability_with_extra(
          gpu_state.gis(), gpu_state.config(), profile, start);
      const int after_score = after.weighted(policy);
      const int damage = before_score > after_score
                             ? before_score - after_score
                             : 0;

      if (!have_candidate ||
          better_placement_candidate(damage, after_score, after.g1me, start,
                                     gpu_index, best)) {
        have_candidate = true;
        best.found = true;
        best.gpu_index = gpu_index;
        best.start = start;
        best.damage = damage;
        best.remaining_score = after_score;
        best.before = before;
        best.after = after;
        best.status = success();
      }
    }
  }

  if (!have_candidate) {
    best.found = false;
    best.status =
        failure(StatusCode::Infeasible, "no GPU has a legal placement");
  }
  return best;
}

}  // namespace mig
