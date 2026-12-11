#include "voxel_topology/voxel_topology.hpp"
#include "benchmark_common.hpp"

#include <cstdint>
#include <limits>
#include <iostream>
#include <string>

using namespace voxel_topology;

namespace {

void print_usage() {
    std::cout << "usage: benchmark_voxel_topology "
                 "[--n 512] [--shape shell|full|nested|random|checker] "
                 "[--adj 6|26] [--thickness 1] [--shells 6] [--repeat 1]\n";
}

}  // namespace

int main(int argc, char** argv) {
    vtbench::BenchmarkOptions options;
    int repeat = 1;
    int show_components = 0;
    bool stream_components = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next_value = [&](const std::string& name) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "missing value for " << name << '\n';
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "--n") options.n = static_cast<std::size_t>(std::stoull(next_value(arg)));
        else if (arg == "--shape") options.shape = next_value(arg);
        else if (arg == "--adj") options.adjacency = std::stoi(next_value(arg));
        else if (arg == "--thickness")
            options.thickness = std::stoi(next_value(arg));
        else if (arg == "--shells") options.shells = std::stoi(next_value(arg));
        else if (arg == "--density")
            options.density = std::stod(next_value(arg));
        else if (arg == "--repeat") repeat = std::stoi(next_value(arg));
        else if (arg == "--show")
            show_components = std::stoi(next_value(arg));
        else if (arg == "--stream") stream_components = true;
        else if (arg == "--help" || arg == "-h") {
            print_usage();
            return 0;
        } else {
            std::cerr << "unknown argument: " << arg << '\n';
            print_usage();
            return 2;
        }
    }

    if (options.adjacency != 6 && options.adjacency != 26) {
        std::cerr << "--adj must be 6 or 26\n";
        return 2;
    }

    const auto generate_start = std::chrono::steady_clock::now();
    std::vector<std::uint8_t> voxels = vtbench::make_shape(options);
    const auto generate_finish = std::chrono::steady_clock::now();

    Dimensions dimensions{options.n, options.n, options.n};
    const Adjacency adjacency =
        options.adjacency == 26 ? Adjacency::Corner26 : Adjacency::Face6;

    double best_seconds = std::numeric_limits<double>::infinity();
    AnalysisResult result;

    auto print_component = [&](const ComponentInfo& component) {
        std::cout << "component id=" << component.id
                  << " count=" << component.voxel_count
                  << " box=[" << component.bounding_box.min_x << ','
                  << component.bounding_box.min_y << ','
                  << component.bounding_box.min_z << "]-["
                  << component.bounding_box.max_x << ','
                  << component.bounding_box.max_y << ','
                  << component.bounding_box.max_z << "]"
                  << " chi=" << component.euler_characteristic
                  << " b0=" << component.beta0_connected_components
                  << " b1=" << component.beta1_tunnels
                  << " b2=" << component.beta2_cavities << '\n';
    };

    if (stream_components) {
        int shown = 0;
        auto emit = [&](const ComponentInfo& component) {
            if (shown < show_components) {
                print_component(component);
                ++shown;
            }
        };
        for (int run = 0; run < repeat; ++run) {
            const auto start = std::chrono::steady_clock::now();
            result = analyze(voxels.data(), dimensions, adjacency, emit);
            const auto finish = std::chrono::steady_clock::now();
            best_seconds = std::min(best_seconds,
                                    vtbench::elapsed_seconds(start, finish));
        }
    } else {
        for (int run = 0; run < repeat; ++run) {
            const auto start = std::chrono::steady_clock::now();
            result = analyze(voxels.data(), dimensions, adjacency);
            const auto finish = std::chrono::steady_clock::now();
            best_seconds = std::min(best_seconds,
                                    vtbench::elapsed_seconds(start, finish));
        }
    }

    std::cout << "shape=" << options.shape << " n=" << options.n
              << " adj=" << options.adjacency
              << " generate_s=" << vtbench::elapsed_seconds(generate_start,
                                                            generate_finish)
              << " analyze_best_s=" << best_seconds
              << " max_rss_bytes=" << vtbench::max_rss_bytes() << '\n';
    std::cout << "foreground=" << result.foreground_voxels
              << " components=" << result.component_count << '\n';
    if (!stream_components) {
        for (int shown = 0;
             shown < show_components &&
             shown < static_cast<int>(result.components.size());
             ++shown) {
            print_component(result.components[shown]);
        }
    }

    return 0;
}
