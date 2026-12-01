#include "tensor_memory_planner.hpp"

#include <iostream>

int main() {
    tmpm::GraphSpec graph;
    graph.name = "branch-view-inplace-demo";

    graph.tensors.push_back(
        tmpm::makePersistentConstant("weights", 2048, 256));
    graph.tensors.push_back(tmpm::makeGraphInput("input", 1024, 64));
    graph.tensors.push_back(tmpm::makeTensor("conv-output", 1024, 256));
    graph.tensors.push_back(tmpm::makeTensor("relu-output", 1024, 256));

    tmpm::TensorSpec slice_view = tmpm::makeTensor("relu-slice-view", 512, 64);
    slice_view.alias_offset = 256;
    graph.tensors.push_back(slice_view);

    graph.tensors.push_back(tmpm::makeTensor("branch-pool", 512, 64));
    graph.tensors.push_back(tmpm::makeTensor("branch-elementwise", 256, 64));
    graph.tensors.push_back(tmpm::makeGraphOutput("graph-output", 256, 64));

    graph.ops.push_back(
        {"conv", {1}, {2}, tmpm::OpKind::Generic, false, {}});
    graph.ops.push_back(
        {"inplace-relu", {2}, {3}, tmpm::OpKind::Generic, true, {}});
    graph.ops.push_back(
        {"slice-view", {3}, {4}, tmpm::OpKind::Slice, false, {}});
    graph.ops.push_back(
        {"pool-branch", {4}, {5}, tmpm::OpKind::Generic, false, {}});
    graph.ops.push_back(
        {"elementwise-branch", {3}, {6}, tmpm::OpKind::Generic, false, {}});
    graph.ops.push_back(
        {"join-output", {5, 6}, {7}, tmpm::OpKind::Generic, false, {}});

    tmpm::PlanResult plan = tmpm::planGraph(graph);
    std::cout << tmpm::formatCertificate(plan.certificate);
    std::cout << "arena_size=" << plan.arena_size_bytes
              << " sequential_baseline=" << plan.sequential_baseline_bytes
              << '\n';

    for (const tmpm::TensorAllocation& allocation : plan.allocations) {
        if (allocation.storage != tmpm::TensorStorage::Arena) {
            continue;
        }
        std::cout << "tensor=" << allocation.name
                  << " id=" << allocation.id
                  << " offset=" << allocation.offset
                  << " size=" << allocation.size_bytes
                  << " align=" << allocation.alignment
                  << " lifetime=[" << allocation.lifetime.first_op << ","
                  << allocation.lifetime.last_op << "]"
                  << " alias_group=" << allocation.alias_group
                  << " storage_group=" << allocation.storage_group << '\n';
    }

    for (const tmpm::ReuseDecision& decision : plan.reuse_decisions) {
        std::cout << "reuse op=" << decision.op << " " << decision.input
                  << " -> " << decision.output
                  << " accepted=" << (decision.accepted ? "yes" : "no")
                  << " reason=" << decision.reason << '\n';
    }

    if (!plan.ok || !plan.certificate.valid) {
        std::cerr << "Planning certificate failed:\n"
                  << tmpm::formatCertificate(plan.certificate);
        return 1;
    }
    return 0;
}
