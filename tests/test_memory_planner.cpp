#include "memplan/memory_planner.h"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++g_failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

memplan::TensorSpec make_tensor(
    std::string id, std::uint64_t size, std::uint64_t alignment,
    int birth, int death) {
    memplan::TensorSpec tensor;
    tensor.id = std::move(id);
    tensor.size_bytes = size;
    tensor.alignment = alignment;
    tensor.birth_op = birth;
    tensor.death_op = death;
    return tensor;
}

const memplan::TensorAssignment& find(const memplan::PlanResult& plan,
                                      const char* id) {
    for (const auto& assignment : plan.assignments) {
        if (assignment.id == id) {
            return assignment;
        }
    }
    throw std::runtime_error(std::string("missing assignment for ") + id);
}

// 1. Basic lifetime reuse on a linear chain.
void test_linear_chain_reuse() {
    std::vector<memplan::TensorSpec> tensors;
    for (int layer = 0; layer < 8; ++layer) {
        tensors.push_back(make_tensor("a" + std::to_string(layer), 1024, 256,
                                      layer, layer + 1));
    }
    memplan::PlanResult result = memplan::plan(tensors);
    check(result.ok, "linear chain plan should succeed: " + result.error);
    check(result.workspace_size < result.naive_no_reuse_peak,
          "linear chain must reuse storage");
    check(result.workspace_size <= 2048,
          "linear chain peak should stay near one tensor width");
    check(result.fragmentation_ratio_x1e4 <= 11000,
          "linear chain fragmentation should be close to 1.0");
}

// 2. View descendants extend the parent lifetime and block early reuse.
void test_view_lifetime_extension() {
    std::vector<memplan::TensorSpec> tensors;
    tensors.push_back(make_tensor("parent", 4096, 256, 0, 1));

    memplan::TensorSpec view = make_tensor("view", 1024, 256, 2, 6);
    view.has_view = true;
    view.view.parent_id = "parent";
    view.view.rel_offset = 512;
    tensors.push_back(view);

    memplan::TensorSpec grandchild = make_tensor("grandchild", 256, 256, 4, 9);
    grandchild.has_view = true;
    grandchild.view.parent_id = "view";
    grandchild.view.rel_offset = 256;
    tensors.push_back(grandchild);

    // Live while the view chain still keeps the parent alive.
    tensors.push_back(make_tensor("rival", 4096, 256, 3, 5));

    memplan::PlanResult result = memplan::plan(tensors);
    check(result.ok, "view plan should succeed: " + result.error);

    const auto& parent = find(result, "parent");
    const auto& view_assignment = find(result, "view");
    const auto& grandchild_assignment = find(result, "grandchild");
    const auto& rival = find(result, "rival");
    check(parent.effective_death_op == 9,
          "parent effective death must extend to the last view death");
    check(view_assignment.offset == parent.offset + 512,
          "view offset must preserve the relative byte offset");
    check(grandchild_assignment.offset == parent.offset + 768,
          "chained view offset must be the sum of relative offsets");
    check(rival.offset != parent.offset,
          "extended parent storage must not be overwritten by a live rival");
    check(result.workspace_size >= 8192,
          "view extension must force a second allocation during the overlap");
}

// 3. Unsafe in-place requests are rejected; a safe one is accepted.
void test_in_place_safety() {
    {
        std::vector<memplan::TensorSpec> tensors;
        tensors.push_back(make_tensor("input", 2048, 256, 0, 3));
        tensors.push_back(make_tensor("consumer", 2048, 256, 1, 3));
        memplan::TensorSpec output = make_tensor("output", 2048, 256, 2, 4);
        output.in_place_of = "input";
        tensors.push_back(output);

        memplan::PlanResult result = memplan::plan(tensors);
        check(result.ok, "unsafe in-place plan should still succeed: " + result.error);
        check(result.in_place_rejections.size() == 1,
              "in-place request with another live consumer must be rejected");
        check(find(result, "input").offset != find(result, "output").offset,
              "rejected in-place pair must use different storage");
    }
    {
        std::vector<memplan::TensorSpec> tensors;
        tensors.push_back(make_tensor("input", 2048, 256, 0, 1));
        memplan::TensorSpec view = make_tensor("view", 512, 256, 1, 5);
        view.has_view = true;
        view.view.parent_id = "input";
        view.view.rel_offset = 0;
        tensors.push_back(view);
        memplan::TensorSpec output = make_tensor("output", 2048, 256, 2, 3);
        output.in_place_of = "input";
        tensors.push_back(output);

        memplan::PlanResult result = memplan::plan(tensors);
        check(result.ok, "view in-place plan should succeed: " + result.error);
        check(result.in_place_rejections.size() == 1,
              "in-place rewrite must be rejected while a derived view is live");
        check(find(result, "input").offset != find(result, "output").offset,
              "view-protected input must not be overwritten");
    }
    {
        std::vector<memplan::TensorSpec> tensors;
        tensors.push_back(make_tensor("input", 2048, 256, 0, 1));
        memplan::TensorSpec output = make_tensor("output", 2048, 256, 1, 2);
        output.in_place_of = "input";
        tensors.push_back(output);
        tensors.push_back(make_tensor("later", 2048, 256, 3, 4));

        memplan::PlanResult result = memplan::plan(tensors);
        check(result.ok, "safe in-place plan should succeed: " + result.error);
        check(result.in_place_rejections.empty(),
              "safe in-place request should be accepted");
        check(find(result, "input").offset == find(result, "output").offset,
              "accepted in-place pair must share one offset");
        check(!find(result, "input").in_place_accepted,
              "source tensor is not itself marked as the in-place output");
        check(find(result, "output").in_place_accepted,
              "output tensor should be marked as in-place accepted");
        check(find(result, "later").offset == find(result, "input").offset,
              "freed in-place storage should be reusable afterward");
    }
}

// 4. Mixed 256/512/1024 byte alignments never violate boundaries or alignment.
void test_mixed_alignment() {
    std::vector<memplan::TensorSpec> tensors;
    const std::uint64_t alignments[] = {256, 512, 256, 1024, 512, 256};
    const std::uint64_t sizes[] = {300, 700, 900, 1300, 100, 260};
    for (int i = 0; i < 6; ++i) {
        tensors.push_back(make_tensor("t" + std::to_string(i), sizes[i],
                                      alignments[i], i, i + 2));
    }
    memplan::PlanResult result = memplan::plan(tensors);
    check(result.ok, "mixed alignment plan should succeed: " + result.error);
    for (const auto& assignment : result.assignments) {
        check(assignment.offset % assignment.alignment == 0,
              "every offset must satisfy its tensor alignment");
        check(assignment.offset + assignment.size_bytes <= result.workspace_size,
              "every tensor must stay inside the workspace");
    }
    memplan::VerifyReport report =
        memplan::verify_plan(tensors, result.assignments, result.workspace_size);
    check(report.ok, "independent verifier must accept the mixed alignment plan");
}

// 5. Residual branches with long-lived skip connections create a complex
// interference graph; planning must compress far below naive allocation.
void test_residual_graph() {
    std::vector<memplan::TensorSpec> tensors;
    constexpr int kBlocks = 12;
    for (int block = 0; block < kBlocks; ++block) {
        const int base = block * 4;
        tensors.push_back(make_tensor("act" + std::to_string(block), 4096, 256,
                                      base, base + 3));
        // Skip tensor spans the whole residual block.
        tensors.push_back(make_tensor("skip" + std::to_string(block), 4096, 256,
                                      base + 1, base + 2));
        tensors.push_back(make_tensor("branch" + std::to_string(block), 2048, 256,
                                      base + 1, base + 1));
        // Safe in-place update: at base+3 the block's own activation consumers
        // are gone and only the independent skip tensor remains.
        memplan::TensorSpec updated =
            make_tensor("upd" + std::to_string(block), 4096, 256, base + 3, base + 4);
        updated.in_place_of = "act" + std::to_string(block);
        tensors.push_back(updated);
    }

    memplan::PlanResult result = memplan::plan(tensors);
    check(result.ok, "residual graph plan should succeed: " + result.error);
    check(result.workspace_size < result.naive_no_reuse_peak,
          "residual graph must reuse memory");

    const double reduction =
        1.0 - (static_cast<double>(result.workspace_size) /
               static_cast<double>(result.naive_no_reuse_peak));
    check(reduction > 0.30,
          "residual graph workspace should shrink by more than 30% vs naive");
    check(result.fragmentation_ratio_x1e4 <= 20000,
          "residual graph fragmentation ratio should stay below 2.0");
    check(result.in_place_rejections.empty(),
          "well-timed residual in-place updates must all be accepted");
    check(find(result, "upd0").in_place_accepted &&
              find(result, "upd0").offset == find(result, "act0").offset,
          "residual in-place update must reuse the activation offset");

    memplan::VerifyReport report =
        memplan::verify_plan(tensors, result.assignments, result.workspace_size);
    check(report.ok, "residual graph must have zero pairwise conflicts");
}

// 6. Pinned tensors reserve storage that activations can never overwrite.
void test_pinned_tensors() {
    std::vector<memplan::TensorSpec> tensors;
    memplan::TensorSpec weight = make_tensor("weight", 4096, 512, 0, 100);
    weight.pinned = true;
    tensors.push_back(weight);
    for (int i = 0; i < 10; ++i) {
        tensors.push_back(make_tensor("tmp" + std::to_string(i), 4096, 256,
                                      i, i + 1));
    }
    memplan::PlanResult result = memplan::plan(tensors);
    check(result.ok, "pinned plan should succeed: " + result.error);
    const auto& weight_assignment = find(result, "weight");
    check(weight_assignment.offset % 512 == 0, "pinned tensor keeps its alignment");
    for (const auto& assignment : result.assignments) {
        if (assignment.id == "weight") {
            continue;
        }
        const bool overlap =
            assignment.offset < weight_assignment.offset + weight_assignment.size_bytes &&
            weight_assignment.offset < assignment.offset + assignment.size_bytes;
        check(!overlap, "no activation may overlap pinned storage");
    }
}

// 7. Structural specification errors are reported rather than silently planned.
void test_invalid_specs() {
    {
        std::vector<memplan::TensorSpec> tensors;
        tensors.push_back(make_tensor("a", 1024, 300, 0, 1));  // Not power of two.
        memplan::PlanResult result = memplan::plan(tensors);
        check(!result.ok, "non-power-of-two alignment must be rejected");
    }
    {
        memplan::TensorSpec a = make_tensor("a", 1024, 256, 0, 1);
        a.has_view = true;
        a.view.parent_id = "b";
        memplan::TensorSpec b = make_tensor("b", 1024, 256, 0, 1);
        b.has_view = true;
        b.view.parent_id = "a";
        std::vector<memplan::TensorSpec> cyclic{a, b};
        memplan::PlanResult result = memplan::plan(cyclic);
        check(!result.ok, "view cycles must be rejected");
    }
    {
        std::vector<memplan::TensorSpec> tensors;
        memplan::TensorSpec view = make_tensor("v", 8192, 256, 0, 1);
        view.has_view = true;
        view.view.parent_id = "p";
        view.view.rel_offset = 0;
        tensors.push_back(view);
        tensors.push_back(make_tensor("p", 1024, 256, 0, 1));
        memplan::PlanResult result = memplan::plan(tensors);
        check(!result.ok, "views escaping the parent allocation must be rejected");
    }
}

// 8. The verifier independently catches deliberately corrupted placements.
void test_verifier_detects_conflicts() {
    std::vector<memplan::TensorSpec> tensors;
    tensors.push_back(make_tensor("a", 1024, 256, 0, 2));
    tensors.push_back(make_tensor("b", 1024, 256, 0, 2));
    memplan::PlanResult result = memplan::plan(tensors);
    check(result.ok, "baseline plan should succeed: " + result.error);

    std::vector<memplan::TensorAssignment> corrupted = result.assignments;
    corrupted[1].offset = corrupted[0].offset;  // Forced overlap while both live.
    memplan::VerifyReport overlap_report =
        memplan::verify_plan(tensors, corrupted, result.workspace_size);
    check(!overlap_report.ok, "verifier must detect an illegal overlap");

    std::vector<memplan::TensorAssignment> bad_alignment = result.assignments;
    bad_alignment[0].offset += 8;  // Breaks 256-byte alignment.
    memplan::VerifyReport alignment_report =
        memplan::verify_plan(tensors, bad_alignment, result.workspace_size + 256);
    check(!alignment_report.ok, "verifier must detect an alignment violation");
}

// 9. Repeated runs are byte-for-byte deterministic.
void test_determinism() {
    std::vector<memplan::TensorSpec> tensors;
    for (int i = 0; i < 24; ++i) {
        const std::uint64_t size = 512 + static_cast<std::uint64_t>((i * 377) % 4096);
        const std::uint64_t alignment = (i % 2 == 0) ? 256U : 512U;
        tensors.push_back(make_tensor("t" + std::to_string(i), size, alignment,
                                      i, i + 3));
    }
    const memplan::PlanResult first = memplan::plan(tensors);
    const memplan::PlanResult second = memplan::plan(tensors);
    check(first.ok && second.ok, "determinism baseline plans should succeed");
    check(first.workspace_size == second.workspace_size,
          "workspace peaks must be deterministic");
    check(first.selected_strategy == second.selected_strategy,
          "selected strategy must be deterministic");
    check(first.assignments.size() == second.assignments.size(),
          "assignment count must match");
    for (std::size_t i = 0; i < first.assignments.size(); ++i) {
        check(first.assignments[i].offset == second.assignments[i].offset,
              "every offset must be reproducible");
    }
}

// 10. The strategy selector picks greedy-breadth when it produces a lower peak.
// Fixed scenario found by an exhaustive seed search; never use randomness here.
void test_breadth_strategy_can_win() {
    struct Spec {
        const char* id;
        std::uint64_t size;
        int birth;
        int death;
    };
    const Spec specs[] = {
        {"t0", 256, 3, 4},    {"t1", 256, 2, 6},    {"t2", 4864, 7, 7},
        {"t3", 4096, 6, 7},   {"t4", 6144, 7, 7},   {"t5", 6144, 7, 9},
        {"t6", 768, 0, 0},    {"t7", 3328, 1, 2},   {"t8", 5120, 6, 6},
        {"t9", 4864, 3, 6},   {"t10", 6144, 2, 3},  {"t11", 4608, 6, 6},
        {"t12", 6144, 3, 6},  {"t13", 2304, 0, 2},  {"t14", 5888, 11, 12},
        {"t15", 512, 7, 9},   {"t16", 2304, 0, 2},  {"t17", 5376, 10, 13},
        {"t18", 4864, 11, 12}, {"t19", 2560, 7, 9}, {"t20", 1792, 0, 2},
        {"t21", 3584, 6, 6},  {"t22", 4608, 9, 10}, {"t23", 2048, 5, 6},
    };
    std::vector<memplan::TensorSpec> tensors;
    for (const Spec& spec : specs) {
        tensors.push_back(make_tensor(spec.id, spec.size, 256, spec.birth, spec.death));
    }
    memplan::PlanResult result = memplan::plan(tensors);
    check(result.ok, "breadth scenario should plan: " + result.error);
    check(result.breadth_peak < result.size_best_fit_peak,
          "this fixed scenario must favor greedy-breadth");
    check(result.selected_strategy == "greedy_breadth",
          "selector must choose the lower-peak greedy-breadth strategy");
    check(result.workspace_size == result.breadth_peak,
          "reported workspace peak must match the selected strategy");
    memplan::VerifyReport report =
        memplan::verify_plan(tensors, result.assignments, result.workspace_size);
    check(report.ok, "breadth-selected plan must pass independent verification");
}

}  // namespace

int main() {
    test_linear_chain_reuse();
    test_view_lifetime_extension();
    test_in_place_safety();
    test_mixed_alignment();
    test_residual_graph();
    test_pinned_tensors();
    test_invalid_specs();
    test_verifier_detects_conflicts();
    test_determinism();
    test_breadth_strategy_can_win();

    if (g_failures == 0) {
        std::cout << "all tests passed\n";
        return 0;
    }
    std::cerr << g_failures << " test(s) failed\n";
    return 1;
}
