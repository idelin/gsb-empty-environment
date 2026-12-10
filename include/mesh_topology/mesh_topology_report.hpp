// SPDX-License-Identifier: MIT
//
// Canonical, language-neutral report used for differential verification
// between the fast engine and the standard-container reference baseline.
// The binary dump is a stable artifact that the benchmark `compare` command
// checks byte-for-byte at the semantic level.

#pragma once

#include <cstdint>
#include <iosfwd>
#include <string>
#include <vector>

#include "mesh_topology/mesh_topology.hpp"

namespace mt {

struct CanonicalLoop {
    std::vector<Index> vertices;      // canonical vertex cycle
    std::vector<uint64_t> edgeKeys;   // sorted canonical edge keys in the loop
    bool closed = true;
};

struct CanonicalReport {
    uint32_t faceCount = 0;
    uint32_t vertexCount = 0;
    uint32_t acceptedFaceCount = 0;
    uint64_t edgeCount = 0;
    uint64_t boundaryEdgeCount = 0;
    uint64_t manifoldEdgeCount = 0;
    uint64_t nonManifoldEdgeCount = 0;

    std::vector<uint64_t> nonManifoldKeys; // sorted
    std::vector<uint64_t> boundaryKeys;    // sorted
    std::vector<CanonicalLoop> loops;      // canonical deterministic order
    std::vector<Index> danglingVertices;  // sorted

    /// Component id per original face (kInvalidFace for rejected faces).
    std::vector<uint32_t> componentOfFace;
    uint32_t shellCount = 0;
    std::vector<uint32_t> shellOffset;    // S+1
    std::vector<FaceId> shellFaces;       // ascending per shell
    std::vector<uint8_t> shellClosed;
    std::vector<uint8_t> shellHasNonManifold;
    std::vector<uint32_t> closedShellIds;

    std::vector<FaceIssue> issues;
};

/// Project a completed Topology into the canonical comparison report.
CanonicalReport makeCanonicalReport(const Topology& topology);

/// Serialize / parse the binary canonical dump (little-endian, magic tagged).
bool writeCanonicalDump(const CanonicalReport& report, std::ostream& out);
bool readCanonicalDump(std::istream& in, CanonicalReport& report);

/// Serialize a Topology directly into the same canonical dump wire format
/// without materializing a copied CanonicalReport (memory-lean benchmark
/// path).
bool writeTopologyCanonicalDump(const Topology& topology, std::ostream& out);

/// Human / grader friendly JSON summary.  When fullShellFaces is true the
/// per-shell face id lists are embedded (large for the 10M mesh).
std::string toJson(const CanonicalReport& report, bool fullShellFaces = false);

/// Deep equality with a human readable first-difference description.
bool reportsEqual(const CanonicalReport& expected,
                  const CanonicalReport& actual,
                  std::string* difference = nullptr);

} // namespace mt
