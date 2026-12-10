// SPDX-License-Identifier: MIT
//
// Minimal mesh file I/O:
//   .mtm  - mt-topology binary (magic MTM1, little-endian), the stress format
//   .obj  - Wavefront OBJ triangles/polygons (fan triangulated), optional v
//   .mtxt - simple text: first line "V F", then V xyz lines, then F triples

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "mesh_topology/mesh_topology.hpp"

namespace mt {

struct MeshData {
    Index vertexCount = 0;
    std::vector<Index> triangles;   // length 3*faceCount
    std::vector<double> positions;  // length 3*vertexCount if coordinates exist
    bool hasPositions = false;
};

/// Load a mesh file, detecting the format from content/extension.
bool loadMeshFile(const std::string& path, MeshData& mesh, std::string& error);

/// Write the compact MTM binary format.
bool writeMtm(const std::string& path, const MeshData& mesh, std::string& error);

/// Detect whether a byte buffer starts with the MTM magic.
bool isMtmBytes(const char* data, size_t size);

} // namespace mt
