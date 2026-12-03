#include "remat/activation_scheduler.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

void check_independently(const remat::Graph& graph,
                         std::uint64_t budget,
                         const remat::Plan& plan) {
    assert(plan.ok());
    const std::size_t n = graph.nodes.size();
    std::vector<char> live(n, 0);
    std::vector<char> done(n, 0);
    std::uint64_t resident = 0;
    std::uint64_t peak = 0;
    double recompute = 0.0;
    double total = 0.0;

    for (std::size_t v = 0; v < n; ++v) {
        if (graph.nodes[v].initial_resident) {
            assert(resident <= budget && graph.nodes[v].mem <= budget - resident);
            resident += graph.nodes[v].mem;
            peak = std::max(peak, resident);
            live[v] = 1;
            done[v] = 1;
        }
    }

    for (std::size_t step = 0; step < plan.commands.size(); ++step) {
        const remat::Command& command = plan.commands[step];
        assert(command.node >= 0);
        const std::size_t v = static_cast<std::size_t>(command.node);
        assert(v < n);
        const remat::Node& node = graph.nodes[v];

        if (command.kind == remat::CommandKind::Evict) {
            assert(live[v]);
            assert(!node.initial_resident && !node.pinned);
            resident -= node.mem;
            live[v] = 0;
            continue;
        }

        if (command.kind == remat::CommandKind::Compute) {
            assert(!done[v]);
        } else {
            assert(done[v]);
            recompute += node.flops;
        }
        assert(!live[v]);
        for (int dep : node.deps) {
            assert(dep >= 0 && static_cast<std::size_t>(dep) < n);
            assert(live[static_cast<std::size_t>(dep)]);
        }
        assert(resident <= budget && node.mem <= budget - resident);
        resident += node.mem;
        peak = std::max(peak, resident);
        live[v] = 1;
        done[v] = 1;
        total += node.flops;
    }

    for (std::size_t v = 0; v < n; ++v) {
        assert(done[v]);
    }
    assert(peak <= budget);
    assert(peak == plan.peak_memory);
    assert(recompute == plan.recompute_flops);
    assert(total == plan.total_flops);
}

remat::Graph make_sequence_chain(int blocks) {
    remat::Graph graph;
    graph.add_node("x0", {}, 8, 1.0, remat::NodeKind::Forward);
    std::vector<int> stream;
    stream.push_back(0);
    for (int block = 0; block < blocks; ++block) {
        const int input = stream.back();
        const int transform = graph.add_node("f" + std::to_string(block),
                                             {input},
                                             16,
                                             20.0,
                                             remat::NodeKind::Forward);
        const int output = graph.add_node("x" + std::to_string(block + 1),
                                          {input, transform},
                                          8,
                                          2.0,
                                          remat::NodeKind::Forward);
        stream.push_back(output);
    }
    const int top = stream.back();
    int gradient = graph.add_node("g_terminal",
                                  {top},
                                  8,
                                  1.0,
                                  remat::NodeKind::Backward);
    for (int block = blocks - 1; block >= 0; --block) {
        const int transform = 1 + block * 2;
        const int input = 1 + (block - 1) * 2;
        const int grad_transform =
            graph.add_node("df" + std::to_string(block),
                           {transform, gradient},
                           16,
                           20.0,
                           remat::NodeKind::Backward);
        const int grad_input = graph.add_node("g" + std::to_string(block),
                                              {gradient, grad_transform},
                                              8,
                                              2.0,
                                              remat::NodeKind::Backward);
        (void)input;
        gradient = grad_input;
    }
    return graph;
}

remat::Graph make_small_diamond() {
    remat::Graph graph;
    graph.add_node("c", {}, 5, 2.0, remat::NodeKind::Forward);
    graph.add_node("d", {}, 5, 2.0, remat::NodeKind::Forward);
    graph.add_node("a", {0}, 5, 3.0, remat::NodeKind::Forward);
    graph.add_node("b", {1}, 5, 3.0, remat::NodeKind::Forward);
    graph.add_node("v", {2, 3}, 0, 1.0, remat::NodeKind::Forward);
    return graph;
}

void test_roomy_schedule() {
    const remat::Graph graph = make_sequence_chain(6);
    const remat::Plan plan = remat::plan(graph, 24 * 6 + 64);
    check_independently(graph, 24 * 6 + 64, plan);
    assert(plan.status == remat::PlanStatus::Optimal);
    assert(plan.recompute_flops == 0.0);
    assert(plan.commands.size() >= graph.nodes.size());
    std::cout << "roomy: commands=" << plan.commands.size()
              << " peak=" << plan.peak_memory << '\n';
}

void test_tight_residual_schedule() {
    const remat::Graph graph = make_sequence_chain(6);
    const std::uint64_t budget = 64;
    remat::PlanOptions options;
    options.beam_width = 256;
    const remat::Plan plan = remat::plan(graph, budget, options);
    assert(plan.ok());
    check_independently(graph, budget, plan);
    assert(plan.peak_memory <= budget);
    assert(plan.recompute_flops > 0.0);
    assert(plan.status == remat::PlanStatus::Feasible ||
           plan.status == remat::PlanStatus::Optimal);
    std::cout << "tight: commands=" << plan.commands.size()
              << " peak=" << plan.peak_memory
              << " recompute_flops=" << plan.recompute_flops << '\n';
}

void test_impossible_budget() {
    const remat::Graph graph = make_sequence_chain(2);
    const remat::Plan plan = remat::plan(graph, 31);
    assert(plan.status == remat::PlanStatus::Infeasible);
    assert(!plan.ok());
    std::cout << "infeasible: " << plan.message << '\n';
}

void test_exact_small_graph() {
    const remat::Graph graph = make_small_diamond();
    remat::PlanOptions options;
    options.beam_width = 32;
    const remat::Plan optimum = remat::plan(graph, 15, options);
    assert(optimum.status == remat::PlanStatus::Optimal);
    check_independently(graph, 15, optimum);
    std::cout << "diamond: commands=" << optimum.commands.size()
              << " recompute_flops=" << optimum.recompute_flops << '\n';

    const remat::Plan impossible = remat::plan(graph, 10, options);
    assert(impossible.status == remat::PlanStatus::Infeasible);
}

void test_empty_and_invalid() {
    remat::Graph empty;
    const remat::Plan plan = remat::plan(empty, 0);
    assert(plan.status == remat::PlanStatus::Optimal);
    assert(plan.commands.empty());
    assert(plan.peak_memory == 0);

    remat::Graph cyclic;
    cyclic.add_node("a", {1}, 1, 1.0);
    cyclic.add_node("b", {0}, 1, 1.0);
    const remat::Plan invalid = remat::plan(cyclic, 10);
    assert(invalid.status == remat::PlanStatus::InvalidInput);
}

void test_initial_resident() {
    remat::Graph graph;
    graph.add_node("weight", {}, 8, 0.0);
    graph[0].initial_resident = true;
    graph.add_node("activation", {0}, 8, 2.0);
    const remat::Plan plan = remat::plan(graph, 16);
    assert(plan.ok());
    assert(plan.peak_memory == 16);
    check_independently(graph, 16, plan);
}

}  // namespace

int main() {
    test_empty_and_invalid();
    test_initial_resident();
    test_roomy_schedule();
    test_tight_residual_schedule();
    test_impossible_budget();
    test_exact_small_graph();
    std::cout << "all activation scheduler tests passed\n";
    return 0;
}
