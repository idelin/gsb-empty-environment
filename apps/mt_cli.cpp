// SPDX-License-Identifier: MIT
//
// mt-topology command line frontend.
//
//   mt-topology build <mesh-file> [options]
//
// Formats: .mtm (binary), .obj, .mtxt (see README).
// Options:
//   --allow-invalid       skip rejected faces and build the valid subset
//                         (default: strict rejection with exit code 3)
//   --json <path>         write JSON report to path (default: stdout)
//   --json-full           embed per-shell face id lists in JSON
//   --dump <path>         write canonical binary dump (for comparison)
//   --no-loops / --no-shells
//                         disable optional analyses
//   -h, --help            show help
//   --version             print version

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "mesh_topology/mesh_mesh_io.hpp"
#include "mesh_topology/mesh_topology.hpp"
#include "mesh_topology/mesh_topology_report.hpp"

namespace {

void printHelp(const char* program) {
    std::cout <<
        "Usage: " << program << " build <mesh-file> [options]\n"
        "       " << program << " --version\n"
        "\n"
        "Build edge-face adjacency, detect non-manifold edges, boundary loops,\n"
        "dangling vertices and closed connected shells.\n"
        "\n"
        "Options:\n"
        "  --allow-invalid     skip degenerate/out-of-range faces (default: reject)\n"
        "  --json <path>       write JSON report to <path> (default: stdout)\n"
        "  --json-full         include per-shell face id lists in JSON\n"
        "  --dump <path>       write canonical binary dump\n"
        "  --no-loops          skip boundary loop extraction\n"
        "  --no-shells         skip shell partition\n"
        "  -h, --help          show this help\n"
        "  --version           print version\n";
}

int writeTextFile(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::trunc);
    if (!out) {
        std::cerr << "error: cannot write " << path << '\n';
        return 2;
    }
    out << content;
    return out ? 0 : 2;
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && (std::strcmp(argv[1], "--version") == 0 ||
                      std::strcmp(argv[1], "-V") == 0)) {
        std::cout << "mt-topology 1.0.0 (C++20, pure standard library)\n";
        return 0;
    }
    if (argc >= 2 && (std::strcmp(argv[1], "--help") == 0 ||
                      std::strcmp(argv[1], "-h") == 0)) {
        printHelp(argv[0]);
        return 0;
    }

    std::vector<std::string> args(argv + 1, argv + argc);
    std::string command;
    std::string meshPath;
    std::string jsonPath;
    std::string dumpPath;
    bool allowInvalid = false;
    bool jsonFull = false;
    bool extractLoops = true;
    bool partitionShells = true;

    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        auto needValue = [&](const char* name) -> std::string {
            if (i + 1 >= args.size()) {
                std::cerr << "error: option " << name << " requires a value\n";
                std::exit(2);
            }
            return args[++i];
        };
        if (arg == "build") {
            command = "build";
        } else if (arg == "--allow-invalid") {
            allowInvalid = true;
        } else if (arg == "--json") {
            jsonPath = needValue("--json");
        } else if (arg == "--json-full") {
            jsonFull = true;
        } else if (arg == "--dump") {
            dumpPath = needValue("--dump");
        } else if (arg == "--no-loops") {
            extractLoops = false;
        } else if (arg == "--no-shells") {
            partitionShells = false;
        } else if (arg == "--help" || arg == "-h") {
            printHelp(argv[0]);
            return 0;
        } else if (arg.starts_with("--")) {
            std::cerr << "error: unknown option " << arg << '\n';
            return 2;
        } else if (meshPath.empty()) {
            meshPath = arg;
        } else {
            std::cerr << "error: unexpected argument " << arg << '\n';
            return 2;
        }
    }

    if (meshPath.empty()) {
        printHelp(argv[0]);
        return 2;
    }

    mt::MeshData mesh;
    std::string error;
    if (!mt::loadMeshFile(meshPath, mesh, error)) {
        std::cerr << "error: " << error << '\n';
        return 2;
    }

    mt::Options options;
    options.vertexCount = mesh.vertexCount;
    options.allowInvalidFaces = allowInvalid;
    options.extractBoundaryLoops = extractLoops;
    options.partitionShells = partitionShells;
    if (mesh.hasPositions) {
        options.positions = std::span<const double>(mesh.positions.data(),
                                                    mesh.positions.size());
    }

    const auto t0 = std::chrono::steady_clock::now();
    mt::Topology topology = mt::buildTopology(
        std::span<const mt::Index>(mesh.triangles.data(), mesh.triangles.size()),
        options);
    const auto t1 = std::chrono::steady_clock::now();
    const double wallSeconds =
        std::chrono::duration<double>(t1 - t0).count();

    mt::CanonicalReport report = mt::makeCanonicalReport(topology);
    const std::string json = mt::toJson(report, jsonFull);
    if (!jsonPath.empty()) {
        if (int rc = writeTextFile(jsonPath, json); rc != 0) return rc;
    } else {
        std::cout << json;
    }
    if (!dumpPath.empty()) {
        std::ofstream dump(dumpPath, std::ios::binary | std::ios::trunc);
        if (!dump || !mt::writeCanonicalDump(report, dump)) {
            std::cerr << "error: cannot write dump " << dumpPath << '\n';
            return 2;
        }
    }

    std::cerr << "faces=" << topology.faceCount
              << " accepted=" << topology.acceptedFaceCount
              << " edges=" << topology.edgeCount()
              << " boundary=" << report.boundaryEdgeCount
              << " nonManifold=" << report.nonManifoldEdgeCount
              << " loops=" << report.loops.size()
              << " shells=" << report.shellCount
              << " closedShells=" << report.closedShellIds.size()
              << " dangling=" << report.danglingVertices.size()
              << " issues=" << topology.issues.size()
              << " build=" << topology.buildSeconds << "s"
              << " wall=" << wallSeconds << "s"
              << " peakRss=" << topology.peakRssBytes << "B\n";

    if (!topology.buildCompleted) {
        std::cerr << "validation rejected " << topology.issues.size()
                  << " face issue(s); use --allow-invalid to build the valid subset\n";
        return 3;
    }
    return 0;
}
