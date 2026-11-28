// SPDX-License-Identifier: MIT
// memplan: zero-dependency static-graph workspace memory planner (C++17).
#ifndef MEMPLAN_MEMORY_PLANNER_H
#define MEMPLAN_MEMORY_PLANNER_H

#include <cstdint>
#include <string>
#include <vector>

namespace memplan {

// Optional binding declaring that this tensor is an external view/slice of
// another (parent) tensor. A view never owns its own allocation: its bytes are
// located at parent.offset + rel_offset.
struct ViewBinding {
    std::string parent_id;
    std::uint64_t rel_offset = 0;
};

// Complete input specification of one tensor.
//
// Lifetime is the closed interval [birth_op, death_op]. Two tensors are
// simultaneously alive exactly when their closed lifetime intervals intersect.
struct TensorSpec {
    std::string id;
    std::uint64_t size_bytes = 0;
    std::uint64_t alignment = 1;   // Must be a non-zero power of two.
    int birth_op = 0;
    int death_op = 0;

    // When set, this tensor (the output) requests sharing the allocation of
    // tensor in_place_of at op birth_op. The planner validates and may reject
    // the request if the source still has another live consumer / derived view.
    std::string in_place_of;

    // When set, this tensor is a non-owning view of parent_id.
    bool has_view = false;
    ViewBinding view;

    // Pinned tensors (weights, graph inputs/outputs) are placed in their own
    // regions whose storage may never be reused by intermediate activations.
    bool pinned = false;
};

// Final resolved placement of one input tensor.
struct TensorAssignment {
    std::string id;
    std::uint64_t offset = 0;          // Absolute byte offset in the workspace.
    std::uint64_t size_bytes = 0;
    std::uint64_t alignment = 1;
    int effective_birth_op = 0;
    int effective_death_op = 0;
    bool in_place_accepted = false;    // True iff an in-place request was honored.
    bool is_view = false;
    std::string view_root_id;          // Owning allocation for a view (itself otherwise).
};

// Result of a planning run.
struct PlanResult {
    bool ok = false;
    std::string error;                // Populated when ok == false.

    std::vector<TensorAssignment> assignments;
    std::uint64_t workspace_size = 0; // Total contiguous workspace peak (bytes).

    // Theoretical lower bound: maximum total bytes of simultaneously live
    // ownership groups, after legal aliasing (in-place + view chains).
    std::uint64_t peak_live_lower_bound = 0;
    // Peak of a naive bump allocator with no lifetime-based reuse.
    std::uint64_t naive_no_reuse_peak = 0;
    // workspace_size / lower bound, scaled by 1e4 (e.g. 12500 == 1.25).
    std::uint64_t fragmentation_ratio_x1e4 = 0;

    std::uint64_t size_best_fit_peak = 0;
    std::uint64_t breadth_peak = 0;
    std::string selected_strategy;    // "size_best_fit" or "greedy_breadth".

    // Human-readable descriptions of rejected in-place requests.
    std::vector<std::string> in_place_rejections;
};

// Independent verification report. The verifier re-derives every rule from the
// original specs instead of trusting planner bookkeeping.
struct VerifyReport {
    bool ok = true;
    std::vector<std::string> violations;
};

// Plan a single contiguous workspace using both deterministic strategies and
// return the best (lowest peak) result. Structural specification errors make
// PlanResult.ok == false; unsafe but well-formed in-place requests are rejected
// and recorded in PlanResult.in_place_rejections instead.
PlanResult plan(const std::vector<TensorSpec>& tensors);

// O(N^2) independent overlap/alignment verification of an existing placement.
// workspace_size == 0 derives the workspace size from the assignments.
VerifyReport verify_plan(const std::vector<TensorSpec>& tensors,
                         const std::vector<TensorAssignment>& assignments,
                         std::uint64_t workspace_size = 0);

// Theoretical peak live bytes computed over raw input tensors (every tensor
// counts its own bytes; in-place/view aliasing is not applied).
std::uint64_t peak_live_bytes_raw(const std::vector<TensorSpec>& tensors);

}  // namespace memplan

#endif  // MEMPLAN_MEMORY_PLANNER_H
