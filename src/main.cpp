#include "cohesion/cohesion.hpp"

#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

void print_usage() {
    std::cerr
        << "usage: cohesion_cli [--vertices N] [--input FILE] [--output FILE]\n"
        << "                     [--fast] [--no-stats] [--no-edge-output]\n";
}

}  // namespace

int main(int argc, char** argv) {
    std::uint32_t vertices = 0;
    bool vertices_set = false;
    std::string input_path;
    std::string output_path;
    bool fast = false;
    bool stats = true;
    bool edge_output = true;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--vertices" && i + 1 < argc) {
            vertices = static_cast<std::uint32_t>(
                std::stoull(argv[++i]));
            vertices_set = true;
        } else if (arg == "--input" && i + 1 < argc) {
            input_path = argv[++i];
        } else if (arg == "--output" && i + 1 < argc) {
            output_path = argv[++i];
        } else if (arg == "--fast") {
            fast = true;
        } else if (arg == "--no-stats") {
            stats = false;
        } else if (arg == "--no-edge-output") {
            edge_output = false;
        } else if (arg == "--help" || arg == "-h") {
            print_usage();
            return 0;
        } else {
            std::cerr << "unknown argument: " << arg << "\n";
            print_usage();
            return 2;
        }
    }

    std::ifstream input_file;
    std::istream* input = &std::cin;
    if (!input_path.empty()) {
        input_file.open(input_path);
        if (!input_file) {
            std::cerr << "cannot open input: " << input_path << "\n";
            return 2;
        }
        input = &input_file;
    }

    std::uint64_t declared_edges = 0;
    if (!vertices_set) {
        if (!(*input >> vertices >> declared_edges)) {
            std::cerr << "expected 'vertex_count edge_count' header\n";
            return 2;
        }
    }

    std::vector<std::uint32_t> endpoints;
    std::uint32_t a = 0;
    std::uint32_t b = 0;
    while (*input >> a >> b) {
        endpoints.push_back(a);
        endpoints.push_back(b);
    }
    const std::size_t edge_count = endpoints.size() / 2;
    if (vertices_set && declared_edges != 0 && declared_edges != edge_count) {
        std::cerr << "declared edge count does not match input\n";
        return 2;
    }

    std::ofstream output_file;
    std::ostream* output = &std::cout;
    if (!output_path.empty()) {
        output_file.open(output_path);
        if (!output_file) {
            std::cerr << "cannot open output: " << output_path << "\n";
            return 2;
        }
        output = &output_file;
    }

    cohesion::Options options;
    options.include_edge_results = false;
    options.include_initial_triangle_support = !fast;
    options.compute_level_statistics = stats;

    std::vector<cohesion::EdgeCohesion> batch;
    batch.reserve(4096);
    auto visitor = [&](const cohesion::EdgeCohesion* records, std::size_t count) {
        if (!edge_output) {
            return;
        }
        batch.assign(records, records + count);
        for (const auto& edge : batch) {
            *output << "e " << edge.u << ' ' << edge.v << ' '
                    << edge.triangle_support << ' ' << edge.trussness << '\n';
        }
    };

    try {
        const auto result = cohesion::analyze(
            vertices,
            cohesion::EdgeList{endpoints.empty() ? nullptr : endpoints.data(),
                               edge_count, 2},
            options, visitor);

        *output << "# vertices " << result.vertex_count << "\n";
        *output << "# edges " << result.edge_count << " duplicate "
                << result.normalization.duplicate_edges << " loops "
                << result.normalization.ignored_self_loops << " triangles "
                << result.triangle_count << " max_core " << result.max_core
                << " max_truss " << result.max_truss << "\n";
        if (edge_output && fast) {
            *output << "# fast mode: support is the peeled residual count\n";
        }
        for (std::uint32_t v = 0; v < vertices; ++v) {
            *output << "c " << v << ' ' << result.core_numbers[v] << '\n';
        }

        auto print_levels = [&](const char* tag,
                                const std::vector<cohesion::LevelStats>& levels) {
            for (const auto& level : levels) {
                *output << tag << ' ' << level.level << ' '
                        << level.vertex_count << ' ' << level.edge_count << ' '
                        << level.component_count << ' '
                        << level.largest_component_vertices << ' '
                        << level.largest_component_edges << '\n';
            }
        };
        print_levels("core-level", result.core_levels);
        print_levels("truss-level", result.truss_levels);
    } catch (const cohesion::CohesionError& error) {
        std::cerr << cohesion::error_code_name(error.code()) << ": "
                  << error.what() << "\n";
        return 1;
    }

    return 0;
}
