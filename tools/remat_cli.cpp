#include "remat/activation_scheduler.hpp"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

bool read_graph(std::istream& input,
                std::uint64_t& budget,
                remat::Graph& graph,
                std::string& error) {
    if (!(input >> budget)) {
        error = "missing memory budget";
        return false;
    }
    std::size_t n = 0;
    if (!(input >> n)) {
        error = "missing node count";
        return false;
    }
    for (std::size_t v = 0; v < n; ++v) {
        std::uint64_t mem = 0;
        double flops = 0.0;
        std::size_t dep_count = 0;
        if (!(input >> mem >> flops >> dep_count)) {
            error = "malformed node " + std::to_string(v);
            return false;
        }
        std::vector<int> deps;
        deps.reserve(dep_count);
        for (std::size_t i = 0; i < dep_count; ++i) {
            int dep = -1;
            if (!(input >> dep)) {
                error = "malformed dependency list for node " + std::to_string(v);
                return false;
            }
            deps.push_back(dep);
        }
        graph.add_node("v" + std::to_string(v), std::move(deps), mem, flops);
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::string path;
    remat::PlanOptions options;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--beam" && i + 1 < argc) {
            options.beam_width = static_cast<std::size_t>(std::stoull(argv[++i]));
        } else if (arg == "--exact-limit" && i + 1 < argc) {
            options.exact_node_limit = static_cast<std::size_t>(std::stoull(argv[++i]));
        } else if (arg == "--states" && i + 1 < argc) {
            options.max_search_states = static_cast<std::size_t>(std::stoull(argv[++i]));
        } else if (arg == "--no-exact") {
            options.try_exact = false;
        } else if (path.empty()) {
            path = arg;
        } else {
            std::cerr << "unexpected argument: " << arg << '\n';
            return 2;
        }
    }

    std::ifstream file;
    std::istream* input = &std::cin;
    if (!path.empty()) {
        file.open(path);
        if (!file) {
            std::cerr << "cannot open " << path << '\n';
            return 2;
        }
        input = &file;
    }

    std::uint64_t budget = 0;
    remat::Graph graph;
    std::string error;
    if (!read_graph(*input, budget, graph, error)) {
        std::cerr << error << '\n';
        return 2;
    }

    const remat::Plan plan = remat::plan(graph, budget, options);
    std::cout << "status " << remat::to_string(plan.status) << '\n';
    std::cout << "peak_memory " << plan.peak_memory << '\n';
    std::cout << "recompute_flops " << plan.recompute_flops << '\n';
    std::cout << "total_flops " << plan.total_flops << '\n';
    std::cout << "expanded_states " << plan.expanded_states << '\n';
    std::cout << "message " << plan.message << '\n';
    std::cout << "commands " << plan.commands.size() << '\n';
    for (const remat::Command& command : plan.commands) {
        std::cout << remat::to_string(command.kind) << ' ' << command.node << '\n';
    }
    return plan.ok() ? 0 : 1;
}
