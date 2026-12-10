// SPDX-License-Identifier: MIT

#include "mesh_topology/mesh_mesh_io.hpp"

#include <cctype>
#include <cstring>
#include <fstream>
#include <sstream>

namespace mt {

namespace {

constexpr char kMtmMagic[4] = {'M', 'T', 'M', '1'};
constexpr uint32_t kMtmVersion = 1;
constexpr uint32_t kMtmFlagPositions = 1u;

uint32_t readU32LE(const unsigned char* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

void writeU32LE(std::ostream& out, uint32_t value) {
    const unsigned char bytes[4] = {
        static_cast<unsigned char>(value & 0xFFu),
        static_cast<unsigned char>((value >> 8) & 0xFFu),
        static_cast<unsigned char>((value >> 16) & 0xFFu),
        static_cast<unsigned char>((value >> 24) & 0xFFu),
    };
    out.write(reinterpret_cast<const char*>(bytes), 4);
}

void writeF64LE(std::ostream& out, double value) {
    uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(value));
    const unsigned char bytes[8] = {
        static_cast<unsigned char>(bits & 0xFFu),
        static_cast<unsigned char>((bits >> 8) & 0xFFu),
        static_cast<unsigned char>((bits >> 16) & 0xFFu),
        static_cast<unsigned char>((bits >> 24) & 0xFFu),
        static_cast<unsigned char>((bits >> 32) & 0xFFu),
        static_cast<unsigned char>((bits >> 40) & 0xFFu),
        static_cast<unsigned char>((bits >> 48) & 0xFFu),
        static_cast<unsigned char>((bits >> 56) & 0xFFu),
    };
    out.write(reinterpret_cast<const char*>(bytes), 8);
}

bool loadMtm(const std::string& path, MeshData& mesh, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "cannot open file: " + path;
        return false;
    }
    char magic[4] = {};
    in.read(magic, 4);
    if (!in || std::memcmp(magic, kMtmMagic, 4) != 0) {
        error = "bad MTM magic";
        return false;
    }
    unsigned char header[16] = {};
    in.read(reinterpret_cast<char*>(header), sizeof(header));
    if (!in) {
        error = "truncated MTM header";
        return false;
    }
    const uint32_t version = readU32LE(header + 0);
    const uint32_t flags = readU32LE(header + 4);
    const uint32_t vertexCount = readU32LE(header + 8);
    const uint32_t faceCount = readU32LE(header + 12);
    if (version != kMtmVersion) {
        error = "unsupported MTM version " + std::to_string(version);
        return false;
    }
    mesh.vertexCount = vertexCount;
    mesh.triangles.resize(size_t(3) * faceCount);
    for (size_t i = 0; i < mesh.triangles.size(); ++i) {
        unsigned char word[4] = {};
        in.read(reinterpret_cast<char*>(word), 4);
        if (!in) {
            error = "truncated MTM index data";
            return false;
        }
        mesh.triangles[i] = readU32LE(word);
    }
    mesh.hasPositions = (flags & kMtmFlagPositions) != 0;
    if (mesh.hasPositions) {
        mesh.positions.resize(size_t(3) * vertexCount);
        for (double& coordinate : mesh.positions) {
            unsigned char word[8] = {};
            in.read(reinterpret_cast<char*>(word), 8);
            if (!in) {
                error = "truncated MTM position data";
                return false;
            }
            uint64_t bits = 0;
            for (int i = 0; i < 8; ++i) {
                bits |= static_cast<uint64_t>(word[i]) << (8 * i);
            }
            std::memcpy(&coordinate, &bits, sizeof(coordinate));
        }
    }
    return true;
}

/// Parse an OBJ vertex index token such as "12", "12/3", "12/3/4".
int parseObjIndex(const std::string& token, int vertexCount) {
    const size_t slash = token.find('/');
    const std::string number = slash == std::string::npos ? token : token.substr(0, slash);
    if (number.empty()) return 0;
    int value = 0;
    try {
        value = std::stoi(number);
    } catch (...) {
        return 0;
    }
    if (value < 0) value = vertexCount + value + 1; // OBJ relative index
    return value - 1;                               // OBJ is 1-based
}

bool loadObj(const std::string& path, MeshData& mesh, std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "cannot open file: " + path;
        return false;
    }
    std::vector<double> positions;
    std::vector<Index> triangles;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream tokens(line);
        std::string kind;
        tokens >> kind;
        if (kind == "v") {
            double x = 0, y = 0, z = 0;
            tokens >> x >> y >> z;
            positions.push_back(x);
            positions.push_back(y);
            positions.push_back(z);
        } else if (kind == "f") {
            std::vector<int> corners;
            std::string token;
            while (tokens >> token) {
                corners.push_back(parseObjIndex(token,
                                                static_cast<int>(positions.size() / 3)));
            }
            if (corners.size() < 3) {
                error = "OBJ face with fewer than 3 vertices";
                return false;
            }
            // Fan triangulation for polygons.
            for (size_t i = 1; i + 1 < corners.size(); ++i) {
                triangles.push_back(static_cast<Index>(corners[0]));
                triangles.push_back(static_cast<Index>(corners[i]));
                triangles.push_back(static_cast<Index>(corners[i + 1]));
            }
        }
    }
    mesh.hasPositions = !positions.empty();
    mesh.positions = std::move(positions);
    mesh.vertexCount = static_cast<Index>(mesh.positions.size() / 3);
    mesh.triangles = std::move(triangles);
    return true;
}

bool loadMtxt(const std::string& path, MeshData& mesh, std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "cannot open file: " + path;
        return false;
    }
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line[0] != '#') break;
    }
    std::istringstream header(line);
    uint32_t vertexCount = 0, faceCount = 0;
    if (!(header >> vertexCount >> faceCount)) {
        error = "MTXT header must be 'V F'";
        return false;
    }
    mesh.vertexCount = vertexCount;
    mesh.positions.resize(size_t(3) * vertexCount, 0.0);
    mesh.hasPositions = true;
    for (uint32_t v = 0; v < vertexCount; ++v) {
        if (!std::getline(in, line)) {
            error = "truncated MTXT vertex block";
            return false;
        }
        std::istringstream vl(line);
        vl >> mesh.positions[size_t(3) * v] >> mesh.positions[size_t(3) * v + 1]
           >> mesh.positions[size_t(3) * v + 2];
    }
    mesh.triangles.resize(size_t(3) * faceCount);
    for (uint32_t f = 0; f < faceCount; ++f) {
        if (!std::getline(in, line)) {
            error = "truncated MTXT face block";
            return false;
        }
        std::istringstream fl(line);
        fl >> mesh.triangles[size_t(3) * f] >> mesh.triangles[size_t(3) * f + 1]
           >> mesh.triangles[size_t(3) * f + 2];
    }
    return true;
}

std::string toLower(std::string value) {
    for (char& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}

} // namespace

bool isMtmBytes(const char* data, size_t size) {
    return size >= 4 && std::memcmp(data, kMtmMagic, 4) == 0;
}

bool loadMeshFile(const std::string& path, MeshData& mesh, std::string& error) {
    const std::string lower = toLower(path);
    if (lower.size() >= 4 && lower.compare(lower.size() - 4, 4, ".mtm") == 0) {
        return loadMtm(path, mesh, error);
    }
    if (lower.size() >= 4 && lower.compare(lower.size() - 4, 4, ".obj") == 0) {
        return loadObj(path, mesh, error);
    }
    if (lower.size() >= 5 && lower.compare(lower.size() - 5, 5, ".mtxt") == 0) {
        return loadMtxt(path, mesh, error);
    }
    // Content sniffing fallback.
    std::ifstream probe(path, std::ios::binary);
    if (!probe) {
        error = "cannot open file: " + path;
        return false;
    }
    char magic[4] = {};
    probe.read(magic, 4);
    if (probe && std::memcmp(magic, kMtmMagic, 4) == 0) {
        return loadMtm(path, mesh, error);
    }
    return loadObj(path, mesh, error);
}

bool writeMtm(const std::string& path, const MeshData& mesh, std::string& error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "cannot write file: " + path;
        return false;
    }
    out.write(kMtmMagic, 4);
    writeU32LE(out, kMtmVersion);
    writeU32LE(out, mesh.hasPositions ? kMtmFlagPositions : 0u);
    writeU32LE(out, mesh.vertexCount);
    writeU32LE(out, static_cast<uint32_t>(mesh.triangles.size() / 3));
    for (Index index : mesh.triangles) writeU32LE(out, index);
    if (mesh.hasPositions) {
        for (double coordinate : mesh.positions) writeF64LE(out, coordinate);
    }
    out.close();
    if (!out) {
        error = "failed writing MTM file: " + path;
        return false;
    }
    return true;
}

} // namespace mt
