#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

#include "cluster.hpp"
#include "gpu.hpp"
#include "placement.hpp"
#include "types.hpp"

namespace mig {

struct ReconfigurationRequest {
  ProfileId profile = ProfileId::G1_10GB;
  bool migratable = false;
  bool active = true;
};

struct PlanStep {
  enum class Kind : std::uint8_t { Destroy, Create };

  Kind kind = Kind::Destroy;
  std::size_t gpu_index = 0;
  GiId gi_id = kInvalidGiId;
  ProfileId profile = ProfileId::G1_10GB;
  std::uint8_t start = 0;
  bool is_new_request = false;
  bool is_relocation = false;
  bool migratable = false;
  bool active = false;
  std::vector<ComputeInstance> cis;
};

struct ReconfigurationPlan {
  bool feasible = false;
  Status status{};
  std::size_t target_gpu_index = 0;
  GiId new_gi_id = kInvalidGiId;
  std::uint32_t relocated_count = 0;
  std::uint32_t destroy_count = 0;
  std::uint32_t create_count = 0;
  std::uint32_t relocation_steps = 0;
  std::uint32_t total_steps = 0;
  std::uint32_t cross_gpu_moves = 0;
  int final_capability_score = 0;
  std::vector<PlanStep> steps;
};

namespace detail {

struct PendingGi {
  GiId id = kInvalidGiId;
  ProfileId profile = ProfileId::G1_10GB;
  bool migratable = false;
  bool active = false;
  bool is_new = false;
  std::size_t source_gpu = 0;
  std::uint8_t source_start = 0;
  std::size_t preferred_gpu = 0;
  std::vector<ComputeInstance> cis;
};

struct MovableRef {
  GiId id = kInvalidGiId;
  std::size_t gpu_index = 0;
};

[[nodiscard]] inline std::size_t popcount64(std::uint64_t value) noexcept {
  std::size_t count = 0;
  while (value != 0U) {
    value = value & (value - 1U);
    ++count;
  }
  return count;
}

struct PackingCandidate {
  std::size_t gpu_index = 0;
  std::uint8_t start = 0;
  std::int64_t slot = 0;
};

[[nodiscard]] inline bool gi_id_in_use(const std::vector<Gpu>& gpus,
                                       GiId id) noexcept {
  if (id == kInvalidGiId) {
    return true;
  }
  for (const Gpu& gpu_state : gpus) {
    if (gpu_state.find(id) != nullptr) {
      return true;
    }
  }
  return false;
}

[[nodiscard]] inline GiId take_fresh_id(const std::vector<Gpu>& gpus,
                                        GiId& next_fresh) noexcept {
  while (next_fresh != kInvalidGiId) {
    if (!gi_id_in_use(gpus, next_fresh)) {
      const GiId result = next_fresh;
      if (next_fresh == std::numeric_limits<GiId>::max()) {
        next_fresh = kInvalidGiId;
      } else {
        next_fresh = static_cast<GiId>(next_fresh + 1U);
      }
      return result;
    }
    if (next_fresh == std::numeric_limits<GiId>::max()) {
      next_fresh = kInvalidGiId;
    } else {
      next_fresh = static_cast<GiId>(next_fresh + 1U);
    }
  }
  return kInvalidGiId;
}

[[nodiscard]] inline bool pack_recursive(
    std::vector<Gpu>& gpus, const std::vector<PendingGi>& pending,
    const std::vector<std::size_t>& order, std::size_t depth,
    std::vector<std::int64_t>& last_slot,
    std::vector<Placement>& placements, std::vector<GiId>& assigned_ids,
    GiId& next_fresh) {
  if (depth == order.size()) {
    return true;
  }

  const std::size_t pending_index = order[depth];
  const PendingGi& item = pending[pending_index];
  const std::size_t profile_index = static_cast<std::size_t>(item.profile);

  std::vector<PackingCandidate> candidates;
  for (std::size_t gpu_index = 0; gpu_index < gpus.size(); ++gpu_index) {
    Gpu& gpu_state = gpus[gpu_index];
    for (std::uint8_t start = 0; start < kSliceCount; ++start) {
      if (!gpu_state.can_place(item.profile, start)) {
        continue;
      }
      const std::int64_t slot =
          static_cast<std::int64_t>(gpu_index) *
              static_cast<std::int64_t>(kSliceCount) +
          static_cast<std::int64_t>(start);
      if (last_slot[profile_index] >= 0 &&
          slot <= last_slot[profile_index]) {
        continue;
      }
      candidates.push_back(PackingCandidate{gpu_index, start, slot});
    }
  }

  std::sort(candidates.begin(), candidates.end(),
            [&item](const PackingCandidate& a, const PackingCandidate& b) {
              const bool a_preferred = a.gpu_index == item.preferred_gpu;
              const bool b_preferred = b.gpu_index == item.preferred_gpu;
              if (a_preferred != b_preferred) {
                return a_preferred;
              }
              if (a.start != b.start) {
                return a.start > b.start;
              }
              if (a.gpu_index != b.gpu_index) {
                return a.gpu_index < b.gpu_index;
              }
              return a.start < b.start;
            });

  for (const PackingCandidate& candidate : candidates) {
    GiId actual_id = item.id;
    if (gi_id_in_use(gpus, actual_id)) {
      actual_id = take_fresh_id(gpus, next_fresh);
      if (actual_id == kInvalidGiId) {
        continue;
      }
    }
    const AllocationResult allocation =
        gpus[candidate.gpu_index].allocate(item.profile, candidate.start,
                                           item.migratable, item.active,
                                           actual_id);
    if (!allocation.ok) {
      continue;
    }

    placements[pending_index] = Placement{candidate.gpu_index,
                                          candidate.start};
    assigned_ids[pending_index] = actual_id;
    const std::int64_t previous_slot = last_slot[profile_index];
    last_slot[profile_index] = candidate.slot;
    if (pack_recursive(gpus, pending, order, depth + 1U, last_slot,
                       placements, assigned_ids, next_fresh)) {
      return true;
    }
    last_slot[profile_index] = previous_slot;
    (void)gpus[candidate.gpu_index].release(actual_id);
  }
  return false;
}

[[nodiscard]] inline bool pack_into(
    std::vector<Gpu>& gpus, const std::vector<PendingGi>& pending,
    std::vector<Placement>& placements,
    std::vector<GiId>& assigned_ids) {
  const std::size_t count = pending.size();
  placements.assign(count, Placement{});
  assigned_ids.resize(count);
  for (std::size_t i = 0; i < count; ++i) {
    assigned_ids[i] = pending[i].id;
  }
  if (count == 0U) {
    return true;
  }
  if (gpus.empty()) {
    return false;
  }

  std::vector<std::size_t> order(count);
  for (std::size_t i = 0; i < count; ++i) {
    order[i] = i;
  }
  std::sort(order.begin(), order.end(),
            [&pending](std::size_t a, std::size_t b) {
              const ProfileSpec& spec_a = profile_spec(pending[a].profile);
              const ProfileSpec& spec_b = profile_spec(pending[b].profile);
              if (spec_a.slice_count != spec_b.slice_count) {
                return spec_a.slice_count > spec_b.slice_count;
              }
              const std::uint8_t starts_a = detail::count_bits(
                  legal_start_mask(pending[a].profile, HardwareConfig{}));
              const std::uint8_t starts_b = detail::count_bits(
                  legal_start_mask(pending[b].profile, HardwareConfig{}));
              if (starts_a != starts_b) {
                return starts_a < starts_b;
              }
              if (pending[a].profile != pending[b].profile) {
                return static_cast<int>(pending[a].profile) <
                       static_cast<int>(pending[b].profile);
              }
              return a < b;
            });

  GiId maximum_id = kInvalidGiId;
  for (const Gpu& gpu_state : gpus) {
    for (const Gi& gi : gpu_state.gis()) {
      if (gi.id > maximum_id) {
        maximum_id = gi.id;
      }
    }
  }
  for (const PendingGi& item : pending) {
    if (item.id > maximum_id) {
      maximum_id = item.id;
    }
  }
  if (maximum_id == std::numeric_limits<GiId>::max()) {
    return false;
  }
  GiId next_fresh = static_cast<GiId>(maximum_id + 1U);

  std::vector<std::int64_t> last_slot(kProfileTable.size(), -1);
  return pack_recursive(gpus, pending, order, 0U, last_slot, placements,
                        assigned_ids, next_fresh);
}

[[nodiscard]] inline GiId next_available_id(const Cluster& cluster) noexcept {
  GiId maximum = kInvalidGiId;
  for (const Gpu& gpu_state : cluster.gpus()) {
    for (const Gi& gi : gpu_state.gis()) {
      if (gi.id > maximum) {
        maximum = gi.id;
      }
    }
  }
  if (maximum == std::numeric_limits<GiId>::max()) {
    return kInvalidGiId;
  }
  return static_cast<GiId>(maximum + 1U);
}

[[nodiscard]] inline int aggregate_score(
    const std::vector<Gpu>& gpus,
    const FragmentationPolicy& policy) noexcept {
  int score = 0;
  for (const Gpu& gpu_state : gpus) {
    score += gpu_state.capability().weighted(policy);
  }
  return score;
}

[[nodiscard]] inline ReconfigurationPlan make_plan_candidate(
    const Cluster& original, std::size_t target_gpu,
    const std::vector<PendingGi>& moved_pending,
    const std::vector<Placement>& moved_placements,
    const std::vector<GiId>& moved_actual_ids,
    const PendingGi& new_item, Placement new_placement,
    const std::vector<Gpu>& final_gpus,
    const FragmentationPolicy& policy) {
  ReconfigurationPlan plan;
  plan.feasible = true;
  plan.status = success();
  plan.target_gpu_index = target_gpu;
  plan.new_gi_id = new_item.id;
  plan.relocated_count =
      static_cast<std::uint32_t>(moved_pending.size());
  plan.destroy_count =
      static_cast<std::uint32_t>(moved_pending.size());
  plan.create_count =
      static_cast<std::uint32_t>(moved_pending.size() + 1U);
  plan.relocation_steps =
      static_cast<std::uint32_t>(moved_pending.size() * 2U);
  plan.total_steps =
      static_cast<std::uint32_t>(plan.destroy_count + plan.create_count);
  plan.final_capability_score = aggregate_score(final_gpus, policy);

  std::vector<PlanStep> destroy_steps;
  for (const PendingGi& item : moved_pending) {
    const Gi* gi = original.gpu(item.source_gpu).find(item.id);
    if (gi == nullptr) {
      plan.feasible = false;
      plan.status =
          failure(StatusCode::InvalidState, "moved GI disappeared");
      return plan;
    }
    PlanStep step;
    step.kind = PlanStep::Kind::Destroy;
    step.gpu_index = item.source_gpu;
    step.gi_id = item.id;
    step.profile = gi->profile;
    step.start = gi->start;
    step.migratable = gi->migratable;
    step.active = gi->active;
    step.cis = gi->cis;
    destroy_steps.push_back(step);
  }
  std::sort(destroy_steps.begin(), destroy_steps.end(),
            [](const PlanStep& a, const PlanStep& b) {
              if (a.gpu_index != b.gpu_index) {
                return a.gpu_index < b.gpu_index;
              }
              return a.gi_id < b.gi_id;
            });
  plan.steps.insert(plan.steps.end(), destroy_steps.begin(),
                    destroy_steps.end());

  std::vector<PlanStep> create_steps;
  for (std::size_t i = 0; i < moved_pending.size(); ++i) {
    const PendingGi& item = moved_pending[i];
    const Placement& placement = moved_placements[i];
    if (placement.gpu_index != item.source_gpu) {
      ++plan.cross_gpu_moves;
    }
    PlanStep step;
    step.kind = PlanStep::Kind::Create;
    step.gpu_index = placement.gpu_index;
    step.gi_id = moved_actual_ids[i];
    step.profile = item.profile;
    step.start = placement.start;
    step.is_relocation = true;
    step.migratable = item.migratable;
    step.active = item.active;
    step.cis = item.cis;
    create_steps.push_back(step);
  }

  PlanStep new_step;
  new_step.kind = PlanStep::Kind::Create;
  new_step.gpu_index = new_placement.gpu_index;
  new_step.gi_id = new_item.id;
  new_step.profile = new_item.profile;
  new_step.start = new_placement.start;
  new_step.is_new_request = true;
  new_step.migratable = new_item.migratable;
  new_step.active = new_item.active;
  create_steps.push_back(new_step);

  std::sort(create_steps.begin(), create_steps.end(),
            [](const PlanStep& a, const PlanStep& b) {
              const int slices_a =
                  static_cast<int>(profile_spec(a.profile).slice_count);
              const int slices_b =
                  static_cast<int>(profile_spec(b.profile).slice_count);
              if (slices_a != slices_b) {
                return slices_a > slices_b;
              }
              if (a.gpu_index != b.gpu_index) {
                return a.gpu_index < b.gpu_index;
              }
              if (a.start != b.start) {
                return a.start < b.start;
              }
              return a.gi_id < b.gi_id;
            });
  plan.steps.insert(plan.steps.end(), create_steps.begin(),
                    create_steps.end());
  return plan;
}

[[nodiscard]] inline bool better_plan(const ReconfigurationPlan& candidate,
                                      const ReconfigurationPlan& current) {
  if (!current.feasible) {
    return true;
  }
  if (candidate.final_capability_score != current.final_capability_score) {
    return candidate.final_capability_score > current.final_capability_score;
  }
  if (candidate.cross_gpu_moves != current.cross_gpu_moves) {
    return candidate.cross_gpu_moves < current.cross_gpu_moves;
  }
  if (candidate.target_gpu_index != current.target_gpu_index) {
    return candidate.target_gpu_index < current.target_gpu_index;
  }
  const std::size_t common =
      std::min(candidate.steps.size(), current.steps.size());
  for (std::size_t i = 0; i < common; ++i) {
    const PlanStep& a = candidate.steps[i];
    const PlanStep& b = current.steps[i];
    if (a.kind != b.kind) {
      return static_cast<int>(a.kind) < static_cast<int>(b.kind);
    }
    if (a.gpu_index != b.gpu_index) {
      return a.gpu_index < b.gpu_index;
    }
    if (a.gi_id != b.gi_id) {
      return a.gi_id < b.gi_id;
    }
    if (a.start != b.start) {
      return a.start < b.start;
    }
  }
  return candidate.steps.size() < current.steps.size();
}

[[nodiscard]] inline bool search_at_k(
    const Cluster& cluster, const ReconfigurationRequest& request,
    GiId fresh_id, std::size_t relocation_count,
    const std::vector<MovableRef>& candidates,
    const std::vector<std::size_t>& targets,
    const FragmentationPolicy& policy,
    ReconfigurationPlan& best_at_level) {
  if (candidates.size() < relocation_count ||
      candidates.size() >= 63U) {
    return false;
  }

  bool found = false;
  const std::uint64_t subset_limit =
      static_cast<std::uint64_t>(1)
      << static_cast<unsigned int>(candidates.size());
  for (std::uint64_t subset = 0; subset < subset_limit; ++subset) {
    if (popcount64(subset) != relocation_count) {
      continue;
    }

    std::vector<Gpu> base = cluster.gpus();
    std::vector<PendingGi> moved_pending;
    moved_pending.reserve(relocation_count);
    for (std::size_t i = 0; i < candidates.size(); ++i) {
      const std::uint64_t bit = static_cast<std::uint64_t>(1)
                               << static_cast<unsigned int>(i);
      if ((subset & bit) == 0U) {
        continue;
      }
      const MovableRef& ref = candidates[i];
      if (ref.gpu_index >= base.size()) {
        continue;
      }
      const Gi* gi = base[ref.gpu_index].find(ref.id);
      if (gi == nullptr) {
        continue;
      }
      PendingGi pending;
      pending.id = gi->id;
      pending.profile = gi->profile;
      pending.migratable = gi->migratable;
      pending.active = gi->active;
      pending.is_new = false;
      pending.source_gpu = ref.gpu_index;
      pending.source_start = gi->start;
      pending.preferred_gpu = ref.gpu_index;
      pending.cis = gi->cis;
      moved_pending.push_back(pending);
      (void)base[ref.gpu_index].release(gi->id);
    }
    if (moved_pending.size() != relocation_count) {
      continue;
    }

    for (std::size_t target : targets) {
      if (target >= base.size()) {
        continue;
      }
      for (std::uint8_t start = 0; start < kSliceCount; ++start) {
        if (!base[target].can_place(request.profile, start)) {
          continue;
        }
        std::vector<Gpu> working = base;
        const AllocationResult allocation = working[target].allocate(
            request.profile, start, request.migratable, request.active,
            fresh_id);
        if (!allocation.ok) {
          continue;
        }

        std::vector<Placement> moved_placements;
        std::vector<GiId> moved_actual_ids;
        if (!pack_into(working, moved_pending, moved_placements,
                       moved_actual_ids)) {
          continue;
        }

        bool valid = true;
        for (const Gpu& gpu_state : working) {
          if (!gpu_state.validate().ok()) {
            valid = false;
            break;
          }
        }
        if (!valid) {
          continue;
        }

        PendingGi new_item;
        new_item.id = fresh_id;
        new_item.profile = request.profile;
        new_item.migratable = request.migratable;
        new_item.active = request.active;
        new_item.is_new = true;
        new_item.source_gpu = target;
        new_item.source_start = start;
        new_item.preferred_gpu = target;
        const Placement new_placement{target, start};

        ReconfigurationPlan candidate = make_plan_candidate(
            cluster, target, moved_pending, moved_placements,
            moved_actual_ids, new_item, new_placement, working, policy);
        if (!candidate.feasible) {
          continue;
        }
        if (!found || better_plan(candidate, best_at_level)) {
          best_at_level = std::move(candidate);
          found = true;
        }
      }
    }
  }
  return found;
}

}  // namespace detail

/// Computes the minimum number of destroy/rebuild operations needed to admit
/// request. Only GIs with migratable == true and active == false are ever
/// removed. Every other GI, including all active GIs, remains a hard obstacle.
///
/// relocations are counted as one destroy + one recreate per moved GI.
/// total_steps additionally includes the single create of the new request.
[[nodiscard]] inline ReconfigurationPlan plan_reconfiguration(
    const Cluster& cluster, const ReconfigurationRequest& request,
    GiId new_gi_id = kInvalidGiId,
    const FragmentationPolicy& policy = FragmentationPolicy{}) {
  ReconfigurationPlan result;
  if (!is_known_profile(request.profile)) {
    result.status = failure(StatusCode::UnknownProfile, "unknown MIG profile");
    return result;
  }
  if (cluster.gpu_count() == 0U) {
    result.status = failure(StatusCode::EmptyCluster, "cluster has no GPUs");
    return result;
  }
  const Status cluster_status = cluster.validate();
  if (!cluster_status.ok()) {
    result.status = cluster_status;
    return result;
  }

  GiId fresh_id = new_gi_id;
  if (fresh_id == kInvalidGiId) {
    fresh_id = detail::next_available_id(cluster);
  }
  if (fresh_id == kInvalidGiId) {
    result.status =
        failure(StatusCode::CapacityExceeded, "no free GI identifier");
    return result;
  }
  for (const Gpu& gpu_state : cluster.gpus()) {
    if (gpu_state.find(fresh_id) != nullptr) {
      result.status =
          failure(StatusCode::DuplicateGi, "new GI identifier already exists");
      return result;
    }
  }

  bool found = false;
  ReconfigurationPlan best;

  // Fast, exact search: the new request stays on one target GPU and only
  // movable GIs currently on that GPU are destroyed. Relocated GIs may land on
  // any GPU with free capacity.
  std::size_t max_movable_on_gpu = 0;
  for (const Gpu& gpu_state : cluster.gpus()) {
    std::size_t movable = 0;
    for (const Gi& gi : gpu_state.gis()) {
      if (gi.movable()) {
        ++movable;
      }
    }
    if (movable > max_movable_on_gpu) {
      max_movable_on_gpu = movable;
    }
  }

  for (std::size_t relocation_count = 0;
       relocation_count <= max_movable_on_gpu; ++relocation_count) {
    bool found_at_level = false;
    ReconfigurationPlan best_at_level;
    for (std::size_t target = 0; target < cluster.gpu_count(); ++target) {
      std::vector<detail::MovableRef> candidates;
      for (const Gi& gi : cluster.gpu(target).gis()) {
        if (gi.movable()) {
          candidates.push_back(detail::MovableRef{gi.id, target});
        }
      }
      if (candidates.size() < relocation_count) {
        continue;
      }
      const std::vector<std::size_t> targets{target};
      ReconfigurationPlan target_best;
      if (!detail::search_at_k(cluster, request, fresh_id, relocation_count,
                               candidates, targets, policy, target_best)) {
        continue;
      }
      if (!found_at_level ||
          detail::better_plan(target_best, best_at_level)) {
        best_at_level = std::move(target_best);
        found_at_level = true;
      }
    }

    if (found_at_level) {
      best = std::move(best_at_level);
      found = true;
      break;
    }
  }

  // Cascading fallback for small clusters: allow movable GIs on other GPUs to
  // be rebuilt as well, which can consolidate destination capacity when a
  // relocated large GI is blocked by movable neighbours on every destination.
  constexpr std::size_t kCascadeLimit = 14U;
  if (!found) {
    std::vector<detail::MovableRef> all_movable;
    std::vector<std::size_t> all_targets;
    for (std::size_t target = 0; target < cluster.gpu_count(); ++target) {
      all_targets.push_back(target);
      for (const Gi& gi : cluster.gpu(target).gis()) {
        if (gi.movable()) {
          all_movable.push_back(detail::MovableRef{gi.id, target});
        }
      }
    }
    if (all_movable.size() <= kCascadeLimit) {
      for (std::size_t relocation_count = 0;
           relocation_count <= all_movable.size(); ++relocation_count) {
        ReconfigurationPlan level;
        if (detail::search_at_k(cluster, request, fresh_id, relocation_count,
                                all_movable, all_targets, policy, level)) {
          best = std::move(level);
          found = true;
          break;
        }
      }
    }
  }

  if (!found) {
    result.status = failure(
        StatusCode::Infeasible,
        "no legal layout fits the request without touching immovable GIs");
    return result;
  }
  return best;
}

/// Applies a plan atomically. All destroy steps are checked before any state is
/// changed; the resulting layout is validated on a copy and committed only on
/// success.
[[nodiscard]] inline Status apply_reconfiguration_plan(
    Cluster& cluster, const ReconfigurationPlan& plan) {
  if (!plan.feasible) {
    return plan.status.ok()
               ? failure(StatusCode::Infeasible, "plan is not feasible")
               : plan.status;
  }

  Cluster working = cluster;
  for (const PlanStep& step : plan.steps) {
    if (step.kind != PlanStep::Kind::Destroy) {
      continue;
    }
    if (step.gpu_index >= working.gpu_count()) {
      return failure(StatusCode::InvalidState, "plan GPU index is invalid");
    }
    const Gi* gi = working.gpu(step.gpu_index).find(step.gi_id);
    if (gi == nullptr) {
      return failure(StatusCode::GiNotFound,
                     "plan refers to a missing GPU instance");
    }
    if (!gi->movable()) {
      return failure(StatusCode::ImmovableGi,
                     "plan attempts to move an active or pinned GI");
    }
    if (gi->profile != step.profile || gi->start != step.start) {
      return failure(StatusCode::StalePlan,
                     "plan was computed for a different GI layout");
    }
    if (gi->migratable != step.migratable || gi->active != step.active) {
      return failure(StatusCode::StalePlan,
                     "GI mobility state changed since planning");
    }
    if (gi->cis.size() != step.cis.size()) {
      return failure(StatusCode::StalePlan,
                     "GI compute-instance layout changed since planning");
    }
    for (std::size_t i = 0; i < gi->cis.size(); ++i) {
      if (gi->cis[i].id != step.cis[i].id ||
          gi->cis[i].compute_slices != step.cis[i].compute_slices) {
        return failure(StatusCode::StalePlan,
                       "GI compute-instance layout changed since planning");
      }
    }
  }

  for (const PlanStep& step : plan.steps) {
    if (step.kind == PlanStep::Kind::Destroy) {
      const Status status = working.gpu(step.gpu_index).release(step.gi_id);
      if (!status.ok()) {
        return status;
      }
    }
  }

  for (const PlanStep& step : plan.steps) {
    if (step.kind != PlanStep::Kind::Create) {
      continue;
    }
    if (step.gpu_index >= working.gpu_count()) {
      return failure(StatusCode::InvalidState, "plan GPU index is invalid");
    }
    const AllocationResult allocation = working.gpu(step.gpu_index).allocate(
        step.profile, step.start, step.migratable, step.active, step.gi_id);
    if (!allocation.ok) {
      return allocation.status;
    }
    for (const ComputeInstance& ci : step.cis) {
      const Status ci_status =
          working.gpu(step.gpu_index)
              .add_compute_instance(step.gi_id, ci.id, ci.compute_slices);
      if (!ci_status.ok()) {
        return ci_status;
      }
    }
  }

  const Status validation = working.validate();
  if (!validation.ok()) {
    return validation;
  }
  cluster = std::move(working);
  return success();
}

[[nodiscard]] inline bool verify_reconfiguration_plan(
    const Cluster& cluster, const ReconfigurationPlan& plan) {
  Cluster copy = cluster;
  return apply_reconfiguration_plan(copy, plan).ok();
}

}  // namespace mig
