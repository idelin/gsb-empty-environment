#include "voxel_topology/voxel_topology.hpp"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace voxel_topology;

namespace {

void print_usage(const char* program) {
    std::cerr
        << "Usage: " << program
        << " --input FILE --nx N --ny N --nz N [--adj 6|26] "
           "[--format jsonl|text] [--output FILE]\n"
        << "Input is contiguous unsigned-byte C-order data with x fastest.\n";
}

std::vector<std::uint8_t> read_raw_file(const std::string& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        throw std::runtime_error("cannot open input file: " + path);
    }
    const std::streamsize size = input.tellg();
    if (size < 0) {
        throw std::runtime_error("cannot determine input file size: " + path);
    }
    input.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> data(static_cast<std::size_t>(size));
    if (size > 0) {
        input.read(reinterpret_cast<char*>(data.data()), size);
        if (!input) {
            throw std::runtime_error("failed reading input file: " + path);
        }
    }
    return data;
}

void print_json_component(std::ostream& out, const ComponentInfo& c) {
    out << "{\"type\":\"component\",\"id\":" << c.id
        << ",\"voxel_count\":" << c.voxel_count
        << ",\"bbox\":{\"min\":[" << c.bounding_box.min_x << ','
        << c.bounding_box.min_y << ',' << c.bounding_box.min_z
        << "],\"max\":[" << c.bounding_box.max_x << ','
        << c.bounding_box.max_y << ',' << c.bounding_box.max_z << "]}"
        << ",\"beta0\":" << c.beta0_connected_components
        << ",\"beta1_tunnels\":" << c.beta1_tunnels
        << ",\"beta2_cavities\":" << c.beta2_cavities
        << ",\"euler_characteristic\":" << c.euler_characteristic << "}\n";
}

void print_text_component(std::ostream& out, const ComponentInfo& c) {
    out << "component " << c.id << " count=" << c.voxel_count
        << " bbox=[" << c.bounding_box.min_x << ',' << c.bounding_box.min_y
        << ',' << c.bounding_box.min_z << "]->[" << c.bounding_box.max_x
        << ',' << c.bounding_box.max_y << ',' << c.bounding_box.max_z
        << "] beta0=" << c.beta0_connected_components
        << " beta1_tunnels=" << c.beta1_tunnels
        << " beta2_cavities=" << c.beta2_cavities
        << " euler=" << c.euler_characteristic << '\n';
}

}  // namespace

int main(int argc, char** argv) {
    std::string input_path;
    std::string output_path;
    std::string format = "jsonl";
    std::size_t nx = 0;
    std::size_t ny = 0;
    std::size_t nz = 0;
    int adjacency = 6;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto value = [&](const std::string& name) -> std::string {
            if (i + 1 >= argc) {
                throw std::runtime_error("missing value for " + name);
            }
            return argv[++i];
        };
        if (arg == "--input") input_path = value(arg);
        else if (arg == "--output") output_path = value(arg);
        else if (arg == "--format") format = value(arg);
        else if (arg == "--nx") nx = std::stoull(value(arg));
        else if (arg == "--ny") ny = std::stoull(value(arg));
        else if (arg == "--nz") nz = std::stoull(value(arg));
        else if (arg == "--adj") adjacency = std::stoi(value(arg));
        else if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        } else {
            throw std::runtime_error("unknown argument: " + arg);
        }
    }

    try {
        if (input_path.empty() || nx == 0 || ny == 0 || nz == 0) {
            print_usage(argv[0]);
            return 2;
        }
        if (format != "jsonl" && format != "text") {
            throw std::runtime_error("--format must be jsonl or text");
        }
        const Adjacency adj =
            adjacency == 26 ? Adjacency::Corner26 : Adjacency::Face6;
        if (adjacency != 6 && adjacency != 26) {
            throw std::runtime_error("--adj must be 6 or 26");
        }

        std::vector<std::uint8_t> data = read_raw_file(input_path);
        const std::size_t expected = nx * ny * nz;
        if (data.size() != expected) {
            throw std::runtime_error(
                "raw file size does not equal --nx*--ny*--nz");
        }

        std::ofstream output_file;
        std::ostream* out = &std::cout;
        if (!output_path.empty()) {
            output_file.open(output_path, std::ios::binary | std::ios::trunc);
            if (!output_file) {
                throw std::runtime_error("cannot open output file: " +
                                         output_path);
            }
            out = &output_file;
        }

        const Dimensions dimensions{nx, ny, nz};
        AnalysisResult summary = analyze(
            data.data(), dimensions, adj,
            [&](const ComponentInfo& component) {
                if (format == "jsonl") {
                    print_json_component(*out, component);
                } else {
                    print_text_component(*out, component);
                }
            });

        if (format == "jsonl") {
            *out << "{\"type\":\"summary\",\"foreground_voxels\":"
                 << summary.foreground_voxels
                 << ",\"component_count\":" << summary.component_count
                 << ",\"dimensions\":[" << nx << ',' << ny << ',' << nz
                 << "],\"adjacency\":" << adjacency << "}\n";
        } else {
            *out << "summary foreground=" << summary.foreground_voxels
                 << " components=" << summary.component_count
                 << " dimensions=" << nx << 'x' << ny << 'x' << nz
                 << " adjacency=" << adjacency << '\n';
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "voxel_topology_cli: " << error.what() << '\n';
        return 1;
    }
}
