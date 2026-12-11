#include "convex_intersection.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

void usage(const char* executable) {
    std::fprintf(
        stderr,
        "usage: %s [--input FILE] [--json] [--epsilon VALUE]\n"
        "Input text format: count, then one 'nx ny nz offset' line per\n"
        "half-space (normal . x <= offset).  A count of zero denotes the\n"
        "whole of R^3.  Read stdin when --input is omitted.\n",
        executable);
}

bool parse_double(std::string_view token, double& value) {
    const char* begin = token.data();
    const char* end = begin + token.size();
    const auto result = std::from_chars(begin, end, value);
    return result.ec == std::errc{} && result.ptr == end;
}

void write_number(std::ostream& out, double value) {
    if (std::isinf(value)) {
        out << (value < 0 ? "-1e999" : "1e999");
    } else {
        out.precision(17);
        out << value;
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::string input_path;
    bool json = false;
    double epsilon = 1.0e-13;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            usage(argv[0]);
            return 0;
        }
        if (arg == "--json") {
            json = true;
        } else if (arg == "--input" && i + 1 < argc) {
            input_path = argv[++i];
        } else if (arg == "--epsilon" && i + 1 < argc) {
            if (!parse_double(argv[++i], epsilon) || !(epsilon > 0)) {
                usage(argv[0]);
                return 2;
            }
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    std::ifstream file;
    std::istream* in = &std::cin;
    if (!input_path.empty()) {
        file.open(input_path);
        if (!file) {
            std::fprintf(stderr, "cannot open %s\n", input_path.c_str());
            return 2;
        }
        in = &file;
    }

    std::size_t count = 0;
    if (!(*in >> count)) {
        std::fprintf(stderr, "cannot read half-space count\n");
        return 2;
    }
    std::vector<polytope::Halfspace> halfspaces;
    halfspaces.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        polytope::Halfspace hs;
        if (!(*in >> hs.normal.x >> hs.normal.y >> hs.normal.z >>
              hs.offset)) {
            std::fprintf(stderr, "cannot read half-space %zu\n", i);
            return 2;
        }
        halfspaces.push_back(hs);
    }

    polytope::Options options;
    options.epsilon = epsilon;
    const polytope::Result result = polytope::intersect(halfspaces, options);
    if (!json) {
        std::printf("status=%s dimension=%d bounded=%d volume=%.17g "
                    "measure=%.17g vertices=%zu edges=%zu faces=%zu\n",
                    polytope::status_name(result.status), result.dimension,
                    result.bounded ? 1 : 0, result.volume, result.measure,
                    result.mesh.vertices.size(), result.mesh.edges.size(),
                    result.mesh.faces.size());
        return result.is_error() ? 3 : 0;
    }

    std::ostream& out = std::cout;
    out << "{\"status\":\"" << polytope::status_name(result.status)
        << "\",\"dimension\":" << result.dimension
        << ",\"bounded\":" << (result.bounded ? "true" : "false")
        << ",\"volume\":";
    write_number(out, result.volume);
    out << ",\"measure\":";
    write_number(out, result.measure);
    out << ",\"recession\":[" << result.recession_direction.x << ','
        << result.recession_direction.y << ','
        << result.recession_direction.z << "],\"vertices\":[";
    for (std::size_t i = 0; i < result.mesh.vertices.size(); ++i) {
        if (i) out << ',';
        out << '[' << result.mesh.vertices[i].x << ','
            << result.mesh.vertices[i].y << ','
            << result.mesh.vertices[i].z << ']';
    }
    out << "],\"edges\":[";
    for (std::size_t i = 0; i < result.mesh.edges.size(); ++i) {
        if (i) out << ',';
        const polytope::Edge& edge = result.mesh.edges[i];
        out << '[' << edge.v0 << ',' << edge.v1 << ',' << edge.f0 << ','
            << edge.f1 << ']';
    }
    out << "],\"faces\":[";
    for (std::size_t i = 0; i < result.mesh.faces.size(); ++i) {
        if (i) out << ',';
        const polytope::Face& face = result.mesh.faces[i];
        out << "{\"v\":[";
        for (std::size_t j = 0; j < face.vertices.size(); ++j) {
            if (j) out << ',';
            out << face.vertices[j];
        }
        out << "],\"normal\":[" << face.normal.x << ',' << face.normal.y
            << ',' << face.normal.z << "],\"offset\":";
        write_number(out, face.offset);
        out << ",\"source\":" << face.source_halfspace << '}';
    }
    out << "]}\n";
    return result.is_error() ? 3 : 0;
}
