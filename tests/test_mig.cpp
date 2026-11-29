#include <mig/mig.hpp>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const char* expression, const char* file,
           int line) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::cerr << file << ":" << line << ": CHECK failed: " << expression
              << '\n';
  }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)

using mig::Capability;
using mig::Cluster;
using mig::FragmentationPolicy;
using mig::Gi;
using mig::GiId;
using mig::Gpu;
using mig::HardwareConfig;
using mig::ProfileId;
using mig::ReconfigurationPlan;
using mig::ReconfigurationRequest;
using mig::StatusCode;

void test_profile_alignment_table() {
  CHECK(mig::profile_spec(ProfileId::G7_80GB).slice_count == 7U);
  CHECK(mig::profile_spec(ProfileId::G4_40GB).slice_count == 4U);
  CHECK(mig::profile_spec(ProfileId::G3_40GB).slice_count == 3U);
  CHECK(mig::profile_spec(ProfileId::G2_20GB).slice_count == 2U);
  CHECK(mig::profile_spec(ProfileId::G1_10GB).slice_count == 1U);
  CHECK(mig::profile_spec(ProfileId::G1_10GB_ME).media_engine);

  const std::vector<std::uint8_t> g7 =
      mig::legal_starts(ProfileId::G7_80GB);
  const std::vector<std::uint8_t> g4 =
      mig::legal_starts(ProfileId::G4_40GB);
  const std::vector<std::uint8_t> g3 =
      mig::legal_starts(ProfileId::G3_40GB);
  const std::vector<std::uint8_t> g2 =
      mig::legal_starts(ProfileId::G2_20GB);
  const std::vector<std::uint8_t> g1 =
      mig::legal_starts(ProfileId::G1_10GB);
  const std::vector<std::uint8_t> g1me =
      mig::legal_starts(ProfileId::G1_10GB_ME);

  CHECK(g7 == std::vector<std::uint8_t>({0}));
  CHECK(g4 == std::vector<std::uint8_t>({0}));
  CHECK(g3 == std::vector<std::uint8_t>({0, 4}));
  CHECK(g2 == std::vector<std::uint8_t>({0, 2, 4}));
  CHECK(g1 == std::vector<std::uint8_t>({0, 1, 2, 3, 4, 5, 6}));
  CHECK(g1me == std::vector<std::uint8_t>({0}));

  CHECK(mig::profile_slice_mask(ProfileId::G7_80GB, 0) == 0x7FU);
  CHECK(mig::profile_slice_mask(ProfileId::G4_40GB, 0) == 0x0FU);
  CHECK(mig::profile_slice_mask(ProfileId::G3_40GB, 0) == 0x07U);
  CHECK(mig::profile_slice_mask(ProfileId::G3_40GB, 4) == 0x70U);
  CHECK(mig::profile_slice_mask(ProfileId::G2_20GB, 2) == 0x0CU);
  CHECK(mig::profile_slice_mask(ProfileId::G1_10GB, 6) == 0x40U);
  CHECK(mig::make_slice_mask(5, 3) == 0U);
}

void test_every_illegal_offset_is_rejected() {
  for (std::uint8_t start = 0; start < mig::kSliceCount; ++start) {
    CHECK(mig::is_legal_placement(ProfileId::G7_80GB, start) ==
          (start == 0U));
    CHECK(mig::is_legal_placement(ProfileId::G4_40GB, start) ==
          (start == 0U));
    CHECK(mig::is_legal_placement(ProfileId::G3_40GB, start) ==
          (start == 0U || start == 4U));
    CHECK(mig::is_legal_placement(ProfileId::G2_20GB, start) ==
          (start == 0U || start == 2U || start == 4U));
    CHECK(mig::is_legal_placement(ProfileId::G1_10GB, start));
    CHECK(mig::is_legal_placement(ProfileId::G1_10GB_ME, start) ==
          (start == 0U));
  }

  Gpu gpu(0);
  const std::uint8_t bad_g3[] = {1, 2, 3, 5, 6};
  for (std::uint8_t start : bad_g3) {
    const mig::AllocationResult result =
        gpu.allocate(ProfileId::G3_40GB, start);
    CHECK(!result.ok);
    CHECK(result.status.code == StatusCode::IllegalStart);
  }
  const mig::AllocationResult bad_g4 =
      gpu.allocate(ProfileId::G4_40GB, 1);
  CHECK(!bad_g4.ok);
  CHECK(bad_g4.status.code == StatusCode::IllegalStart);
  const mig::AllocationResult bad_g2 =
      gpu.allocate(ProfileId::G2_20GB, 1);
  CHECK(!bad_g2.ok);
  CHECK(bad_g2.status.code == StatusCode::IllegalStart);
  const mig::AllocationResult bad_g7 =
      gpu.allocate(ProfileId::G7_80GB, 3);
  CHECK(!bad_g7.ok);
  CHECK(bad_g7.status.code == StatusCode::IllegalStart);
  const mig::AllocationResult bad_me =
      gpu.allocate(ProfileId::G1_10GB_ME, 1);
  CHECK(!bad_me.ok);
  CHECK(bad_me.status.code == StatusCode::MediaEngineUnavailable);
  const mig::AllocationResult out_of_range =
      gpu.allocate(ProfileId::G1_10GB, 7);
  CHECK(!out_of_range.ok);
  CHECK(out_of_range.status.code == StatusCode::IllegalStart);
  CHECK(!mig::is_legal_placement(ProfileId::G1_10GB, 7));
  const mig::AllocationResult unknown =
      gpu.allocate(static_cast<ProfileId>(99), 0);
  CHECK(!unknown.ok);
  CHECK(unknown.status.code == StatusCode::UnknownProfile);

  const mig::AllocationResult first = gpu.allocate(ProfileId::G1_10GB, 0);
  CHECK(first.ok);
  const mig::AllocationResult overlap = gpu.allocate(ProfileId::G1_10GB, 0);
  CHECK(!overlap.ok);
  CHECK(overlap.status.code == StatusCode::Overlap);
}

void test_media_engine_is_a_singleton_resource() {
  Gpu gpu(0);
  const mig::AllocationResult first =
      gpu.allocate(ProfileId::G1_10GB_ME, 0);
  CHECK(first.ok);
  const mig::AllocationResult second =
      gpu.allocate(ProfileId::G1_10GB_ME, 0);
  CHECK(!second.ok);
  CHECK(second.status.code == StatusCode::MediaEngineUnavailable);

  HardwareConfig alternate;
  alternate.media_engine_start_mask = static_cast<std::uint8_t>(0x08);
  Gpu alternate_gpu(1, alternate);
  CHECK(!mig::is_legal_placement(ProfileId::G1_10GB_ME, 0, alternate));
  CHECK(mig::is_legal_placement(ProfileId::G1_10GB_ME, 3, alternate));
  CHECK(alternate_gpu.allocate(ProfileId::G1_10GB_ME, 3).ok);

  HardwareConfig multiple_slots;
  multiple_slots.media_engine_start_mask = static_cast<std::uint8_t>(0x09);
  const Gpu multiple_gpu(2, multiple_slots);
  CHECK(mig::legal_starts(ProfileId::G1_10GB_ME, multiple_slots) ==
        std::vector<std::uint8_t>({0, 3}));
  CHECK(multiple_gpu.capability().g1me == 1U);

  Cluster cluster = Cluster::uniform(2);
  CHECK(cluster.gpu(0).allocate(ProfileId::G1_10GB, 0).ok);
  const mig::ClusterPlacementResult me =
      cluster.place(ProfileId::G1_10GB_ME, false, false);
  CHECK(me.ok);
  CHECK(me.gpu_index == 1U);
  CHECK(me.start == 0U);
}

void test_one_g_avoids_offset_zero() {
  Cluster cluster = Cluster::uniform(1);
  const mig::PlacementDecision first =
      mig::choose_placement(cluster, ProfileId::G1_10GB);
  CHECK(first.found);
  CHECK(first.start == 6U);
  CHECK(first.damage > 0);

  const mig::ClusterPlacementResult placed_one =
      cluster.place(ProfileId::G1_10GB, true, false);
  CHECK(placed_one.ok);
  CHECK(placed_one.start == 6U);

  const mig::PlacementDecision second =
      mig::choose_placement(cluster, ProfileId::G1_10GB);
  CHECK(second.found);
  CHECK(second.start == 5U);
  CHECK(cluster.place(ProfileId::G1_10GB, true, false).start == 5U);

  const mig::PlacementDecision third =
      mig::choose_placement(cluster, ProfileId::G1_10GB);
  CHECK(third.found);
  CHECK(third.start == 4U);
  CHECK(cluster.place(ProfileId::G1_10GB, true, false).start == 4U);

  CHECK(cluster.gpu(0).can_place(ProfileId::G4_40GB, 0));
  CHECK(cluster.gpu(0).can_place(ProfileId::G1_10GB_ME, 0));
  CHECK(cluster.place(ProfileId::G4_40GB, false, true).ok);
  CHECK(cluster.gpu(0).can_place(ProfileId::G1_10GB_ME, 0) == false);

  Cluster me_cluster = Cluster::uniform(1);
  CHECK(me_cluster.place(ProfileId::G1_10GB, true, false).start == 6U);
  CHECK(me_cluster.place(ProfileId::G1_10GB, true, false).start == 5U);
  CHECK(me_cluster.place(ProfileId::G1_10GB, true, false).start == 4U);
  const mig::ClusterPlacementResult me =
      me_cluster.place(ProfileId::G1_10GB_ME, false, false);
  CHECK(me.ok);
  CHECK(me.start == 0U);
}

void test_large_profiles_protect_offset_zero() {
  Cluster cluster = Cluster::uniform(1);
  const mig::PlacementDecision g3 =
      mig::choose_placement(cluster, ProfileId::G3_40GB);
  CHECK(g3.found);
  CHECK(g3.start == 4U);
  CHECK(cluster.place(ProfileId::G3_40GB, false, false).ok);
  CHECK(cluster.gpu(0).can_place(ProfileId::G4_40GB, 0));

  Cluster g2_cluster = Cluster::uniform(1);
  const mig::PlacementDecision g2 =
      mig::choose_placement(g2_cluster, ProfileId::G2_20GB);
  CHECK(g2.found);
  CHECK(g2.start == 4U);
  CHECK(g2_cluster.place(ProfileId::G2_20GB, false, false).ok);
  CHECK(g2_cluster.gpu(0).can_place(ProfileId::G4_40GB, 0));
  CHECK(g2_cluster.gpu(0).can_place(ProfileId::G3_40GB, 0));
}

void test_compute_instance_capacity() {
  Gpu gpu(0);
  const mig::AllocationResult gi_two =
      gpu.allocate(ProfileId::G2_20GB, 2);
  CHECK(gi_two.ok);
  CHECK(gpu.add_compute_instance(gi_two.id, 1, 1).ok());
  CHECK(gpu.add_compute_instance(gi_two.id, 2, 1).ok());
  const mig::Status third = gpu.add_compute_instance(gi_two.id, 3, 1);
  CHECK(!third.ok());
  CHECK(third.code == StatusCode::ComputeInstanceLimit);
  CHECK(gpu.remove_compute_instance(gi_two.id, 2).ok());
  CHECK(gpu.add_compute_instance(gi_two.id, 3, 1).ok());
  CHECK(!gpu.add_compute_instance(gi_two.id, 4, 1).ok());

  const mig::AllocationResult gi_one =
      gpu.allocate(ProfileId::G1_10GB, 6);
  CHECK(gi_one.ok);
  CHECK(gpu.add_compute_instance(gi_one.id, 10, 1).ok());
  const mig::Status one_limit =
      gpu.add_compute_instance(gi_one.id, 11, 1);
  CHECK(!one_limit.ok());
  CHECK(one_limit.code == StatusCode::ComputeInstanceLimit);

  Gpu four_gpu(1);
  const mig::AllocationResult gi_four =
      four_gpu.allocate(ProfileId::G4_40GB, 0);
  CHECK(gi_four.ok);
  CHECK(four_gpu.add_compute_instance(gi_four.id, 20, 2).ok());
  CHECK(four_gpu.add_compute_instance(gi_four.id, 21, 2).ok());
  const mig::Status overflow =
      four_gpu.add_compute_instance(gi_four.id, 22, 1);
  CHECK(!overflow.ok());
  CHECK(overflow.code == StatusCode::ComputeSliceOverflow);
  const mig::Status zero =
      four_gpu.add_compute_instance(gi_four.id, 23, 0);
  CHECK(!zero.ok());
  CHECK(zero.code == StatusCode::InvalidComputeSlice);
  const mig::Status duplicate =
      four_gpu.add_compute_instance(gi_four.id, 20, 1);
  CHECK(!duplicate.ok());
  CHECK(duplicate.code == StatusCode::DuplicateComputeInstance);
  CHECK(!four_gpu.add_compute_instance(9999, 30, 1).ok());
  CHECK(four_gpu.add_compute_instance(9999, 30, 1).code ==
        StatusCode::GiNotFound);
  CHECK(gpu.validate().ok());
  CHECK(four_gpu.validate().ok());
}

void test_crossbar_bridge_slice_policy() {
  HardwareConfig strict;
  strict.strict_slice3_crossbar = true;
  Gpu gpu(0, strict);
  const mig::AllocationResult bridge =
      gpu.allocate(ProfileId::G1_10GB, 3);
  CHECK(bridge.ok);
  CHECK(!gpu.can_place(ProfileId::G3_40GB, 4));
  CHECK(!gpu.can_place(ProfileId::G3_40GB, 0));
  const mig::AllocationResult conflict =
      gpu.allocate(ProfileId::G3_40GB, 4);
  CHECK(!conflict.ok);
  CHECK(conflict.status.code == StatusCode::CrossbarConflict);

  HardwareConfig permissive;
  Gpu relaxed(1, permissive);
  const mig::AllocationResult relaxed_bridge =
      relaxed.allocate(ProfileId::G1_10GB, 3);
  CHECK(relaxed_bridge.ok);
  CHECK(relaxed.can_place(ProfileId::G3_40GB, 4));
  CHECK(relaxed.can_place(ProfileId::G3_40GB, 0));

  HardwareConfig alternate_media = strict;
  alternate_media.media_engine_start_mask =
      static_cast<std::uint8_t>(0x08);
  Gpu alternate_me(2, alternate_media);
  CHECK(alternate_me.allocate(ProfileId::G1_10GB_ME, 3).ok);
  CHECK(!alternate_me.can_place(ProfileId::G3_40GB, 4));
  CHECK(!alternate_me.can_place(ProfileId::G3_40GB, 0));
}

void test_structural_validation() {
  Gi invalid;
  invalid.id = 1;
  invalid.profile = ProfileId::G3_40GB;
  invalid.start = 1;
  Gpu invalid_gpu(0, HardwareConfig{}, std::vector<Gi>({invalid}));
  CHECK(invalid_gpu.validate().code == StatusCode::IllegalStart);

  Gi zero_id = invalid;
  zero_id.id = mig::kInvalidGiId;
  zero_id.start = 0;
  Gpu zero_id_gpu(0, HardwareConfig{}, std::vector<Gi>({zero_id}));
  CHECK(zero_id_gpu.validate().code == StatusCode::InvalidState);

  Gi first;
  first.id = 1;
  first.profile = ProfileId::G1_10GB;
  first.start = 0;
  Gi second = first;
  second.id = 2;
  Gpu overlap_gpu(0, HardwareConfig{}, std::vector<Gi>({first, second}));
  CHECK(overlap_gpu.validate().code == StatusCode::Overlap);

  Gi duplicate_id = second;
  duplicate_id.start = 1;
  duplicate_id.id = 1;
  Gpu duplicate_gpu(0, HardwareConfig{},
                    std::vector<Gi>({first, duplicate_id}));
  CHECK(duplicate_gpu.validate().code == StatusCode::DuplicateGi);

  Gi bad_ci;
  bad_ci.id = 3;
  bad_ci.profile = ProfileId::G2_20GB;
  bad_ci.start = 2;
  bad_ci.cis.push_back(mig::ComputeInstance{1, 2});
  bad_ci.cis.push_back(mig::ComputeInstance{2, 1});
  Gpu bad_ci_gpu(0, HardwareConfig{}, std::vector<Gi>({bad_ci}));
  CHECK(bad_ci_gpu.validate().code == StatusCode::ComputeSliceOverflow);
}

void test_planner_no_op_and_fragmentation_choice() {
  Cluster cluster = Cluster::uniform(1);
  ReconfigurationRequest request;
  request.profile = ProfileId::G4_40GB;
  const ReconfigurationPlan plan =
      mig::plan_reconfiguration(cluster, request);
  CHECK(plan.feasible);
  CHECK(plan.relocated_count == 0U);
  CHECK(plan.destroy_count == 0U);
  CHECK(plan.create_count == 1U);
  CHECK(plan.relocation_steps == 0U);
  CHECK(plan.total_steps == 1U);
  CHECK(plan.steps.size() == 1U);
  CHECK(plan.steps[0].kind == mig::PlanStep::Kind::Create);
  CHECK(plan.steps[0].start == 0U);
  CHECK(mig::apply_reconfiguration_plan(cluster, plan).ok());
  CHECK(cluster.gpu(0).find(plan.new_gi_id) != nullptr);

  Cluster one_g = Cluster::uniform(1);
  ReconfigurationRequest one_g_request;
  one_g_request.profile = ProfileId::G1_10GB;
  const ReconfigurationPlan one_g_plan =
      mig::plan_reconfiguration(one_g, one_g_request);
  CHECK(one_g_plan.feasible);
  CHECK(one_g_plan.steps.size() == 1U);
  CHECK(one_g_plan.steps[0].start == 6U);
}

void test_planner_minimal_two_gi_relocation() {
  Cluster cluster = Cluster::uniform(1);
  const mig::AllocationResult first =
      cluster.gpu(0).allocate(ProfileId::G1_10GB, 0, true, false);
  const mig::AllocationResult second =
      cluster.gpu(0).allocate(ProfileId::G1_10GB, 1, true, false);
  CHECK(first.ok);
  CHECK(second.ok);

  ReconfigurationRequest request;
  request.profile = ProfileId::G4_40GB;
  const ReconfigurationPlan plan =
      mig::plan_reconfiguration(cluster, request);
  CHECK(plan.feasible);
  CHECK(plan.relocated_count == 2U);
  CHECK(plan.destroy_count == 2U);
  CHECK(plan.create_count == 3U);
  CHECK(plan.relocation_steps == 4U);
  CHECK(plan.total_steps == 5U);
  CHECK(plan.cross_gpu_moves == 0U);
  CHECK(plan.steps.size() == 5U);
  CHECK(plan.steps[0].kind == mig::PlanStep::Kind::Destroy);
  CHECK(plan.steps[1].kind == mig::PlanStep::Kind::Destroy);
  CHECK(plan.steps[2].kind == mig::PlanStep::Kind::Create);
  CHECK(plan.steps[3].kind == mig::PlanStep::Kind::Create);
  CHECK(plan.steps[4].kind == mig::PlanStep::Kind::Create);
  CHECK(mig::verify_reconfiguration_plan(cluster, plan));
  CHECK(mig::apply_reconfiguration_plan(cluster, plan).ok());
  CHECK(cluster.gpu(0).validate().ok());
  bool found_g4 = false;
  GiId new_id = mig::kInvalidGiId;
  for (const Gi& gi : cluster.gpu(0).gis()) {
    if (gi.profile == ProfileId::G4_40GB) {
      found_g4 = true;
      new_id = gi.id;
    }
  }
  CHECK(found_g4);
  CHECK(new_id == plan.new_gi_id);
  CHECK(cluster.gpu(0).gis().size() == 3U);
}

void test_planner_one_gi_is_enough() {
  Cluster cluster = Cluster::uniform(1);
  const GiId fixed_a =
      cluster.gpu(0).allocate(ProfileId::G1_10GB, 0, false, true).id;
  const GiId fixed_b =
      cluster.gpu(0).allocate(ProfileId::G1_10GB, 1, false, true).id;
  const GiId fixed_c =
      cluster.gpu(0).allocate(ProfileId::G1_10GB, 2, false, true).id;
  const GiId fixed_d =
      cluster.gpu(0).allocate(ProfileId::G1_10GB, 3, false, true).id;
  const GiId movable =
      cluster.gpu(0).allocate(ProfileId::G1_10GB, 4, true, false).id;
  CHECK(fixed_a != mig::kInvalidGiId);
  CHECK(fixed_b != mig::kInvalidGiId);
  CHECK(fixed_c != mig::kInvalidGiId);
  CHECK(fixed_d != mig::kInvalidGiId);
  CHECK(movable != mig::kInvalidGiId);

  ReconfigurationRequest request;
  request.profile = ProfileId::G2_20GB;
  const ReconfigurationPlan plan =
      mig::plan_reconfiguration(cluster, request);
  CHECK(plan.feasible);
  CHECK(plan.relocated_count == 1U);
  CHECK(plan.total_steps == 3U);
  CHECK(plan.steps.size() == 3U);
  CHECK(plan.steps[0].gi_id == movable);
  CHECK(mig::apply_reconfiguration_plan(cluster, plan).ok());
  CHECK(cluster.gpu(0).validate().ok());
  CHECK(cluster.gpu(0).find(fixed_a) != nullptr);
  CHECK(cluster.gpu(0).find(fixed_b) != nullptr);
  CHECK(cluster.gpu(0).find(fixed_c) != nullptr);
  CHECK(cluster.gpu(0).find(fixed_d) != nullptr);
  CHECK(cluster.gpu(0).find(plan.new_gi_id) != nullptr);
}

void test_planner_preserves_compute_instances() {
  Cluster cluster = Cluster::uniform(1);
  const mig::AllocationResult movable =
      cluster.gpu(0).allocate(ProfileId::G1_10GB, 0, true, false);
  CHECK(movable.ok);
  CHECK(cluster.gpu(0).add_compute_instance(movable.id, 77, 1).ok());

  ReconfigurationRequest request;
  request.profile = ProfileId::G4_40GB;
  const ReconfigurationPlan plan =
      mig::plan_reconfiguration(cluster, request);
  CHECK(plan.feasible);
  CHECK(plan.relocated_count == 1U);
  CHECK(mig::apply_reconfiguration_plan(cluster, plan).ok());

  GiId recreated_id = mig::kInvalidGiId;
  for (const mig::PlanStep& step : plan.steps) {
    if (step.kind == mig::PlanStep::Kind::Create && step.is_relocation) {
      recreated_id = step.gi_id;
    }
  }
  CHECK(recreated_id != mig::kInvalidGiId);
  const Gi* recreated = cluster.gpu(0).find(recreated_id);
  CHECK(recreated != nullptr);
  if (recreated != nullptr) {
    CHECK(recreated->profile == ProfileId::G1_10GB);
    CHECK(recreated->cis.size() == 1U);
    if (recreated->cis.size() == 1U) {
      CHECK(recreated->cis[0].id == 77U);
      CHECK(recreated->cis[0].compute_slices == 1U);
    }
  }
}

void test_planner_never_touches_active_or_pinned_gis() {
  Cluster cluster = Cluster::uniform(1);
  const mig::AllocationResult fixed =
      cluster.gpu(0).allocate(ProfileId::G4_40GB, 0, false, true);
  CHECK(fixed.ok);
  ReconfigurationRequest request;
  request.profile = ProfileId::G4_40GB;
  const ReconfigurationPlan plan =
      mig::plan_reconfiguration(cluster, request);
  CHECK(!plan.feasible);
  CHECK(plan.status.code == StatusCode::Infeasible);
  CHECK(plan.steps.empty());
  const mig::Status applied =
      mig::apply_reconfiguration_plan(cluster, plan);
  CHECK(!applied.ok());
  CHECK(cluster.gpu(0).find(fixed.id) != nullptr);

  ReconfigurationPlan stale;
  stale.feasible = true;
  stale.status = mig::success();
  const Gi* fixed_gi = cluster.gpu(0).find(fixed.id);
  CHECK(fixed_gi != nullptr);
  mig::PlanStep destroy;
  destroy.kind = mig::PlanStep::Kind::Destroy;
  destroy.gpu_index = 0;
  destroy.gi_id = fixed.id;
  if (fixed_gi != nullptr) {
    destroy.profile = fixed_gi->profile;
    destroy.start = fixed_gi->start;
  }
  stale.steps.push_back(destroy);
  const mig::Status immutable =
      mig::apply_reconfiguration_plan(cluster, stale);
  CHECK(!immutable.ok());
  CHECK(immutable.code == StatusCode::ImmovableGi);
  CHECK(cluster.gpu(0).find(fixed.id) != nullptr);
}

void test_planner_cross_gpu_relocation() {
  Cluster cluster = Cluster::uniform(2);
  for (std::uint8_t start = 0; start < 4U; ++start) {
    const mig::AllocationResult result =
        cluster.gpu(0).allocate(ProfileId::G1_10GB, start, true, false);
    CHECK(result.ok);
  }
  for (std::uint8_t start = 4; start < 7U; ++start) {
    const mig::AllocationResult result =
        cluster.gpu(0).allocate(ProfileId::G1_10GB, start, false, true);
    CHECK(result.ok);
  }
  const mig::AllocationResult blocker =
      cluster.gpu(1).allocate(ProfileId::G1_10GB, 0, false, true);
  CHECK(blocker.ok);

  ReconfigurationRequest request;
  request.profile = ProfileId::G4_40GB;
  const ReconfigurationPlan plan =
      mig::plan_reconfiguration(cluster, request);
  CHECK(plan.feasible);
  CHECK(plan.target_gpu_index == 0U);
  CHECK(plan.relocated_count == 4U);
  CHECK(plan.cross_gpu_moves == 4U);
  CHECK(plan.total_steps == 9U);
  CHECK(mig::apply_reconfiguration_plan(cluster, plan).ok());
  CHECK(cluster.gpu(0).validate().ok());
  CHECK(cluster.gpu(1).validate().ok());
  bool gpu_zero_has_g4 = false;
  for (const Gi& gi : cluster.gpu(0).gis()) {
    if (gi.profile == ProfileId::G4_40GB) {
      gpu_zero_has_g4 = true;
    }
  }
  CHECK(gpu_zero_has_g4);
}

void test_planner_cascading_destination_defragmentation() {
  Cluster cluster = Cluster::uniform(3);

  CHECK(cluster.gpu(0)
            .allocate(ProfileId::G1_10GB, 4, false, true)
            .ok);
  CHECK(cluster.gpu(0)
            .allocate(ProfileId::G3_40GB, 0, true, false)
            .ok);
  CHECK(cluster.gpu(0)
            .allocate(ProfileId::G1_10GB, 3, true, false)
            .ok);

  CHECK(cluster.gpu(1)
            .allocate(ProfileId::G4_40GB, 0, false, true)
            .ok);
  for (std::uint8_t start = 4; start < 7U; ++start) {
    CHECK(cluster.gpu(1)
              .allocate(ProfileId::G1_10GB, start, false, true)
              .ok);
  }

  CHECK(cluster.gpu(1)
            .validate()
            .ok());

  CHECK(cluster.gpu(2)
            .allocate(ProfileId::G4_40GB, 0, false, true)
            .ok);
  CHECK(cluster.gpu(2)
            .allocate(ProfileId::G1_10GB, 4, true, false)
            .ok);

  ReconfigurationRequest request;
  request.profile = ProfileId::G4_40GB;
  const ReconfigurationPlan plan =
      mig::plan_reconfiguration(cluster, request);
  CHECK(plan.feasible);
  CHECK(plan.target_gpu_index == 0U);
  CHECK(plan.relocated_count == 3U);
  CHECK(plan.destroy_count == 3U);
  CHECK(plan.create_count == 4U);
  CHECK(plan.total_steps == 7U);
  CHECK(mig::apply_reconfiguration_plan(cluster, plan).ok());
  CHECK(cluster.gpu(0).validate().ok());
  CHECK(cluster.gpu(1).validate().ok());
  CHECK(cluster.gpu(2).validate().ok());

  bool gpu_zero_has_g4 = false;
  for (const Gi& gi : cluster.gpu(0).gis()) {
    if (gi.profile == ProfileId::G4_40GB) {
      gpu_zero_has_g4 = true;
    }
  }
  CHECK(gpu_zero_has_g4);
  bool gpu_two_has_g3 = false;
  for (const Gi& gi : cluster.gpu(2).gis()) {
    if (gi.profile == ProfileId::G3_40GB) {
      gpu_two_has_g3 = true;
    }
  }
  CHECK(gpu_two_has_g3);
}

void test_plan_rejects_stale_layout() {
  Cluster cluster = Cluster::uniform(1);
  const mig::AllocationResult moving =
      cluster.gpu(0).allocate(ProfileId::G1_10GB, 0, true, false);
  CHECK(moving.ok);
  ReconfigurationRequest request;
  request.profile = ProfileId::G4_40GB;
  const ReconfigurationPlan plan =
      mig::plan_reconfiguration(cluster, request);
  CHECK(plan.feasible);
  CHECK(mig::apply_reconfiguration_plan(cluster, plan).ok());

  const mig::Status replay =
      mig::apply_reconfiguration_plan(cluster, plan);
  CHECK(!replay.ok());
  CHECK(replay.code == StatusCode::GiNotFound ||
        replay.code == StatusCode::StalePlan ||
        replay.code == StatusCode::DuplicateGi);
}

void test_capability_reporting() {
  const Gpu empty(0);
  const Capability capability = empty.capability();
  CHECK(capability.g4 == 1U);
  CHECK(capability.g3 == 2U);
  CHECK(capability.g2 == 3U);
  CHECK(capability.g1me == 1U);
  CHECK(capability.g1 == 7U);
  CHECK(capability.free_slices == 7U);
  CHECK(capability.weighted(FragmentationPolicy{}) > 0);

  Gpu occupied(0);
  CHECK(occupied.allocate(ProfileId::G1_10GB, 0).ok);
  const Capability after = occupied.capability();
  CHECK(after.g4 == 0U);
  CHECK(after.g1me == 0U);
  CHECK(after.free_slices == 6U);
}

void run_all() {
  test_profile_alignment_table();
  test_every_illegal_offset_is_rejected();
  test_media_engine_is_a_singleton_resource();
  test_one_g_avoids_offset_zero();
  test_large_profiles_protect_offset_zero();
  test_compute_instance_capacity();
  test_crossbar_bridge_slice_policy();
  test_structural_validation();
  test_planner_no_op_and_fragmentation_choice();
  test_planner_minimal_two_gi_relocation();
  test_planner_one_gi_is_enough();
  test_planner_preserves_compute_instances();
  test_planner_never_touches_active_or_pinned_gis();
  test_planner_cross_gpu_relocation();
  test_planner_cascading_destination_defragmentation();
  test_plan_rejects_stale_layout();
  test_capability_reporting();
}

}  // namespace

int main() {
  run_all();
  if (g_failures != 0) {
    std::cerr << g_failures << " of " << g_checks << " checks failed\n";
    return 1;
  }
  std::cout << g_checks << " checks passed\n";
  return 0;
}
