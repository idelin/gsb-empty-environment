// SPDX-License-Identifier: MIT

#include "mesh_topology/mesh_topology_report.hpp"

#include <cmath>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <type_traits>

namespace mt {

namespace {

constexpr char kDumpMagic[8] = {'M', 'T', 'T', 'O', 'P', 'O', '1', '\0'};
constexpr uint32_t kDumpVersion = 1;

void putBytes(std::ostream& out, const void* data, size_t size) {
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
}

void putU8(std::ostream& out, uint8_t value) {
    out.put(static_cast<char>(value));
}

void putU32(std::ostream& out, uint32_t value) {
    unsigned char bytes[4] = {
        static_cast<unsigned char>(value & 0xFFu),
        static_cast<unsigned char>((value >> 8) & 0xFFu),
        static_cast<unsigned char>((value >> 16) & 0xFFu),
        static_cast<unsigned char>((value >> 24) & 0xFFu),
    };
    putBytes(out, bytes, sizeof(bytes));
}

void putU64(std::ostream& out, uint64_t value) {
    unsigned char bytes[8];
    for (int i = 0; i < 8; ++i) {
        bytes[i] = static_cast<unsigned char>((value >> (8 * i)) & 0xFFu);
    }
    putBytes(out, bytes, sizeof(bytes));
}

void putF64(std::ostream& out, double value) {
    uint64_t bits = 0;
    static_assert(sizeof(double) == sizeof(uint64_t), "double must be 8 bytes");
    std::memcpy(&bits, &value, sizeof(value));
    putU64(out, bits);
}

bool getBytes(std::istream& in, void* data, size_t size) {
    in.read(static_cast<char*>(data), static_cast<std::streamsize>(size));
    return static_cast<bool>(in);
}

bool getU8(std::istream& in, uint8_t& value) {
    char byte = 0;
    if (!in.get(byte)) return false;
    value = static_cast<uint8_t>(byte);
    return true;
}

bool getU32(std::istream& in, uint32_t& value) {
    unsigned char bytes[4] = {};
    if (!getBytes(in, bytes, sizeof(bytes))) return false;
    value = static_cast<uint32_t>(bytes[0]) |
            (static_cast<uint32_t>(bytes[1]) << 8) |
            (static_cast<uint32_t>(bytes[2]) << 16) |
            (static_cast<uint32_t>(bytes[3]) << 24);
    return true;
}

bool getU64(std::istream& in, uint64_t& value) {
    unsigned char bytes[8] = {};
    if (!getBytes(in, bytes, sizeof(bytes))) return false;
    value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<uint64_t>(bytes[i]) << (8 * i);
    }
    return true;
}

bool getF64(std::istream& in, double& value) {
    uint64_t bits = 0;
    if (!getU64(in, bits)) return false;
    std::memcpy(&value, &bits, sizeof(value));
    return true;
}

template <class T>
std::string jsonIntArray(const std::vector<T>& values) {
    std::ostringstream out;
    out << '[';
    for (size_t i = 0; i < values.size(); ++i) {
        if (i) out << ',';
        out << static_cast<uint64_t>(values[i]);
    }
    out << ']';
    return out.str();
}

} // namespace

CanonicalReport makeCanonicalReport(const Topology& t) {
    CanonicalReport report;
    report.faceCount = t.faceCount;
    report.vertexCount = t.vertexCount;
    report.acceptedFaceCount = t.acceptedFaceCount;
    report.edgeCount = t.edgeKeys.size();

    uint64_t boundary = 0;
    uint64_t manifold = 0;
    uint64_t nonManifold = 0;
    for (uint8_t kind : t.edgeKind) {
        if (kind == static_cast<uint8_t>(EdgeClass::Boundary)) ++boundary;
        else if (kind == static_cast<uint8_t>(EdgeClass::Manifold)) ++manifold;
        else ++nonManifold;
    }
    report.boundaryEdgeCount = boundary;
    report.manifoldEdgeCount = manifold;
    report.nonManifoldEdgeCount = nonManifold;

    report.nonManifoldKeys.resize(t.nonManifoldEdgeIds.size());
    for (size_t i = 0; i < t.nonManifoldEdgeIds.size(); ++i) {
        report.nonManifoldKeys[i] = t.edgeKey(t.nonManifoldEdgeIds[i]);
    }
    report.boundaryKeys.resize(t.boundaryEdgeIds.size());
    for (size_t i = 0; i < t.boundaryEdgeIds.size(); ++i) {
        report.boundaryKeys[i] = t.edgeKey(t.boundaryEdgeIds[i]);
    }

    report.loops.reserve(t.loopCount());
    for (uint32_t id = 0; id < t.loopCount(); ++id) {
        LoopView view = t.loop(id);
        CanonicalLoop loop;
        loop.closed = view.closed();
        loop.vertices.resize(view.vertexCount());
        loop.edgeKeys.resize(view.edgeCount());
        for (uint32_t i = 0; i < view.vertexCount(); ++i) {
            loop.vertices[i] = view.vertex(i);
        }
        for (uint32_t i = 0; i < view.edgeCount(); ++i) {
            loop.edgeKeys[i] = t.edgeKey(view.edgeId(i));
        }
        std::sort(loop.edgeKeys.begin(), loop.edgeKeys.end());
        report.loops.push_back(std::move(loop));
    }

    report.danglingVertices = t.danglingVertices;
    report.componentOfFace = t.componentOfFace;
    report.shellCount = t.shellCount();
    report.shellOffset = t.shellOffset;
    report.shellFaces = t.shellFaces;
    report.shellClosed = t.shellClosed;
    report.shellHasNonManifold = t.shellHasNonManifold;
    report.closedShellIds = t.closedShellIds;
    report.issues = t.issues;
    return report;
}

bool writeCanonicalDump(const CanonicalReport& r, std::ostream& out) {
    if (!out) return false;
    putBytes(out, kDumpMagic, sizeof(kDumpMagic));
    putU32(out, kDumpVersion);
    putU32(out, r.faceCount);
    putU32(out, r.vertexCount);
    putU32(out, r.acceptedFaceCount);
    putU64(out, r.edgeCount);
    putU64(out, r.boundaryEdgeCount);
    putU64(out, r.manifoldEdgeCount);
    putU64(out, r.nonManifoldEdgeCount);

    putU32(out, static_cast<uint32_t>(r.nonManifoldKeys.size()));
    for (uint64_t key : r.nonManifoldKeys) putU64(out, key);
    putU32(out, static_cast<uint32_t>(r.boundaryKeys.size()));
    for (uint64_t key : r.boundaryKeys) putU64(out, key);

    putU32(out, static_cast<uint32_t>(r.loops.size()));
    for (const CanonicalLoop& loop : r.loops) {
        putU32(out, static_cast<uint32_t>(loop.vertices.size()));
        for (Index v : loop.vertices) putU32(out, v);
        putU32(out, static_cast<uint32_t>(loop.edgeKeys.size()));
        for (uint64_t key : loop.edgeKeys) putU64(out, key);
        putU8(out, loop.closed ? 1u : 0u);
    }

    putU32(out, static_cast<uint32_t>(r.danglingVertices.size()));
    for (Index v : r.danglingVertices) putU32(out, v);

    putU32(out, r.faceCount);
    for (uint32_t c : r.componentOfFace) putU32(out, c);

    putU32(out, r.shellCount);
    for (uint32_t offset : r.shellOffset) putU32(out, offset);
    for (FaceId f : r.shellFaces) putU32(out, f);
    for (uint8_t closed : r.shellClosed) putU8(out, closed);
    for (uint8_t nonManifold : r.shellHasNonManifold) putU8(out, nonManifold);

    putU32(out, static_cast<uint32_t>(r.closedShellIds.size()));
    for (uint32_t id : r.closedShellIds) putU32(out, id);

    putU32(out, static_cast<uint32_t>(r.issues.size()));
    for (const FaceIssue& issue : r.issues) {
        putU32(out, issue.face);
        putU8(out, static_cast<uint8_t>(issue.code));
        putU8(out, issue.slot);
        putU32(out, issue.index);
        putF64(out, issue.area);
    }
    out.flush();
    return static_cast<bool>(out);
}

bool writeTopologyCanonicalDump(const Topology& t, std::ostream& out) {
    if (!out) return false;
    putBytes(out, kDumpMagic, sizeof(kDumpMagic));
    putU32(out, kDumpVersion);
    putU32(out, t.faceCount);
    putU32(out, t.vertexCount);
    putU32(out, t.acceptedFaceCount);
    putU64(out, t.edgeKeys.size());

    uint64_t boundary = 0, manifold = 0, nonManifold = 0;
    for (uint8_t kind : t.edgeKind) {
        if (kind == static_cast<uint8_t>(EdgeClass::Boundary)) ++boundary;
        else if (kind == static_cast<uint8_t>(EdgeClass::Manifold)) ++manifold;
        else ++nonManifold;
    }
    putU64(out, boundary);
    putU64(out, manifold);
    putU64(out, nonManifold);

    putU32(out, static_cast<uint32_t>(t.nonManifoldEdgeIds.size()));
    for (uint32_t id : t.nonManifoldEdgeIds) putU64(out, t.edgeKey(id));
    putU32(out, static_cast<uint32_t>(t.boundaryEdgeIds.size()));
    for (uint32_t id : t.boundaryEdgeIds) putU64(out, t.edgeKey(id));

    putU32(out, t.loopCount());
    for (uint32_t id = 0; id < t.loopCount(); ++id) {
        LoopView loop = t.loop(id);
        putU32(out, loop.vertexCount());
        for (uint32_t i = 0; i < loop.vertexCount(); ++i) {
            putU32(out, loop.vertex(i));
        }
        std::vector<uint64_t> edgeKeys;
        edgeKeys.reserve(loop.edgeCount());
        for (uint32_t i = 0; i < loop.edgeCount(); ++i) {
            edgeKeys.push_back(t.edgeKey(loop.edgeId(i)));
        }
        std::sort(edgeKeys.begin(), edgeKeys.end());
        putU32(out, static_cast<uint32_t>(edgeKeys.size()));
        for (uint64_t key : edgeKeys) putU64(out, key);
        putU8(out, loop.closed() ? 1u : 0u);
    }

    putU32(out, static_cast<uint32_t>(t.danglingVertices.size()));
    for (Index v : t.danglingVertices) putU32(out, v);

    putU32(out, t.faceCount);
    for (uint32_t c : t.componentOfFace) putU32(out, c);

    putU32(out, t.shellCount());
    for (uint32_t offset : t.shellOffset) putU32(out, offset);
    for (FaceId f : t.shellFaces) putU32(out, f);
    for (uint8_t closed : t.shellClosed) putU8(out, closed);
    for (uint8_t flag : t.shellHasNonManifold) putU8(out, flag);

    putU32(out, static_cast<uint32_t>(t.closedShellIds.size()));
    for (uint32_t id : t.closedShellIds) putU32(out, id);

    putU32(out, static_cast<uint32_t>(t.issues.size()));
    for (const FaceIssue& issue : t.issues) {
        putU32(out, issue.face);
        putU8(out, static_cast<uint8_t>(issue.code));
        putU8(out, issue.slot);
        putU32(out, issue.index);
        putF64(out, issue.area);
    }
    out.flush();
    return static_cast<bool>(out);
}

bool readCanonicalDump(std::istream& in, CanonicalReport& r) {
    char magic[8] = {};
    if (!getBytes(in, magic, sizeof(magic)) ||
        std::memcmp(magic, kDumpMagic, sizeof(kDumpMagic)) != 0) {
        return false;
    }
    uint32_t version = 0;
    if (!getU32(in, version) || version != kDumpVersion) return false;

    if (!getU32(in, r.faceCount) || !getU32(in, r.vertexCount) ||
        !getU32(in, r.acceptedFaceCount)) {
        return false;
    }
    if (!getU64(in, r.edgeCount) || !getU64(in, r.boundaryEdgeCount) ||
        !getU64(in, r.manifoldEdgeCount) ||
        !getU64(in, r.nonManifoldEdgeCount)) {
        return false;
    }

    uint32_t count = 0;
    if (!getU32(in, count)) return false;
    r.nonManifoldKeys.resize(count);
    for (uint64_t& key : r.nonManifoldKeys) {
        if (!getU64(in, key)) return false;
    }
    if (!getU32(in, count)) return false;
    r.boundaryKeys.resize(count);
    for (uint64_t& key : r.boundaryKeys) {
        if (!getU64(in, key)) return false;
    }

    if (!getU32(in, count)) return false;
    r.loops.resize(count);
    for (CanonicalLoop& loop : r.loops) {
        uint32_t vertexCount = 0;
        if (!getU32(in, vertexCount)) return false;
        loop.vertices.resize(vertexCount);
        for (Index& v : loop.vertices) {
            if (!getU32(in, v)) return false;
        }
        uint32_t edgeKeyCount = 0;
        if (!getU32(in, edgeKeyCount)) return false;
        loop.edgeKeys.resize(edgeKeyCount);
        for (uint64_t& key : loop.edgeKeys) {
            if (!getU64(in, key)) return false;
        }
        uint8_t closed = 0;
        if (!getU8(in, closed)) return false;
        loop.closed = closed != 0;
    }

    if (!getU32(in, count)) return false;
    r.danglingVertices.resize(count);
    for (Index& v : r.danglingVertices) {
        if (!getU32(in, v)) return false;
    }

    uint32_t componentCount = 0;
    if (!getU32(in, componentCount)) return false;
    r.componentOfFace.resize(componentCount);
    for (uint32_t& c : r.componentOfFace) {
        if (!getU32(in, c)) return false;
    }

    if (!getU32(in, r.shellCount)) return false;
    r.shellOffset.resize(r.shellCount + 1);
    for (uint32_t& offset : r.shellOffset) {
        if (!getU32(in, offset)) return false;
    }
    const uint32_t shellFaceCount =
        r.shellCount == 0 ? 0 : r.shellOffset[r.shellCount];
    r.shellFaces.resize(shellFaceCount);
    for (FaceId& f : r.shellFaces) {
        if (!getU32(in, f)) return false;
    }
    r.shellClosed.resize(r.shellCount);
    r.shellHasNonManifold.resize(r.shellCount);
    for (uint8_t& flag : r.shellClosed) {
        if (!getU8(in, flag)) return false;
    }
    for (uint8_t& flag : r.shellHasNonManifold) {
        if (!getU8(in, flag)) return false;
    }

    if (!getU32(in, count)) return false;
    r.closedShellIds.resize(count);
    for (uint32_t& id : r.closedShellIds) {
        if (!getU32(in, id)) return false;
    }

    if (!getU32(in, count)) return false;
    r.issues.resize(count);
    for (FaceIssue& issue : r.issues) {
        uint8_t code = 0;
        if (!getU32(in, issue.face) || !getU8(in, code) ||
            !getU8(in, issue.slot) || !getU32(in, issue.index) ||
            !getF64(in, issue.area)) {
            return false;
        }
        issue.code = static_cast<IssueCode>(code);
    }
    return static_cast<bool>(in) || in.eof();
}

std::string toJson(const CanonicalReport& r, bool fullShellFaces) {
    std::ostringstream out;
    out << "{\n";
    out << "  \"format\": \"mt-canonical-report/1\",\n";
    out << "  \"faceCount\": " << r.faceCount << ",\n";
    out << "  \"vertexCount\": " << r.vertexCount << ",\n";
    out << "  \"acceptedFaceCount\": " << r.acceptedFaceCount << ",\n";
    out << "  \"edgeCount\": " << r.edgeCount << ",\n";
    out << "  \"edgeCounts\": {\"boundary\": " << r.boundaryEdgeCount
        << ", \"manifold\": " << r.manifoldEdgeCount
        << ", \"nonManifold\": " << r.nonManifoldEdgeCount << "},\n";
    out << "  \"nonManifoldEdges\": " << jsonIntArray(r.nonManifoldKeys) << ",\n";
    out << "  \"boundaryEdges\": " << jsonIntArray(r.boundaryKeys) << ",\n";

    out << "  \"boundaryLoops\": [";
    for (size_t i = 0; i < r.loops.size(); ++i) {
        if (i) out << ',';
        const CanonicalLoop& loop = r.loops[i];
        out << "{\"closed\": " << (loop.closed ? "true" : "false")
            << ", \"vertices\": " << jsonIntArray(loop.vertices)
            << ", \"edgeKeys\": " << jsonIntArray(loop.edgeKeys) << '}';
    }
    out << "],\n";

    out << "  \"danglingVertices\": " << jsonIntArray(r.danglingVertices) << ",\n";

    out << "  \"shells\": [";
    for (uint32_t c = 0; c < r.shellCount; ++c) {
        if (c) out << ',';
        const uint32_t begin = r.shellOffset[c];
        const uint32_t end = r.shellOffset[c + 1];
        out << "{\"id\": " << c
            << ", \"faceCount\": " << (end - begin)
            << ", \"closed\": " << (r.shellClosed[c] ? "true" : "false")
            << ", \"hasNonManifoldEdge\": "
            << (r.shellHasNonManifold[c] ? "true" : "false");
        if (fullShellFaces) {
            std::vector<FaceId> faces(r.shellFaces.begin() + begin,
                                      r.shellFaces.begin() + end);
            out << ", \"faces\": " << jsonIntArray(faces);
        }
        out << '}';
    }
    out << "],\n";
    out << "  \"closedShellIds\": " << jsonIntArray(r.closedShellIds) << ",\n";

    out << "  \"issues\": [";
    for (size_t i = 0; i < r.issues.size(); ++i) {
        if (i) out << ',';
        const FaceIssue& issue = r.issues[i];
        out << "{\"face\": " << issue.face
            << ", \"code\": \"";
        switch (issue.code) {
            case IssueCode::OutOfRange: out << "OutOfRange"; break;
            case IssueCode::DuplicateVertex: out << "DuplicateVertex"; break;
            case IssueCode::ZeroArea: out << "ZeroArea"; break;
        }
        out << "\", \"slot\": " << static_cast<unsigned>(issue.slot)
            << ", \"index\": " << issue.index
            << ", \"area\": " << std::setprecision(17) << issue.area << '}';
    }
    out << "]\n}\n";
    return out.str();
}

bool reportsEqual(const CanonicalReport& expected,
                  const CanonicalReport& actual,
                  std::string* difference) {
    auto fail = [&](const std::string& message) {
        if (difference) *difference = message;
        return false;
    };
    auto compareVectors = [&](const auto& a, const auto& b,
                               const std::string& name) -> bool {
        if (a.size() != b.size()) {
            return fail(name + " size mismatch: " + std::to_string(a.size()) +
                        " vs " + std::to_string(b.size()));
        }
        for (size_t i = 0; i < a.size(); ++i) {
            if (a[i] != b[i]) {
                return fail(name + " first mismatch at index " +
                           std::to_string(i) + ": " + std::to_string(a[i]) +
                           " vs " + std::to_string(b[i]));
            }
        }
        return true;
    };

    if (expected.faceCount != actual.faceCount)
        return fail("faceCount mismatch");
    if (expected.vertexCount != actual.vertexCount)
        return fail("vertexCount mismatch");
    if (expected.acceptedFaceCount != actual.acceptedFaceCount)
        return fail("acceptedFaceCount mismatch");
    if (expected.edgeCount != actual.edgeCount)
        return fail("edgeCount mismatch");
    if (expected.boundaryEdgeCount != actual.boundaryEdgeCount)
        return fail("boundaryEdgeCount mismatch");
    if (expected.manifoldEdgeCount != actual.manifoldEdgeCount)
        return fail("manifoldEdgeCount mismatch");
    if (expected.nonManifoldEdgeCount != actual.nonManifoldEdgeCount)
        return fail("nonManifoldEdgeCount mismatch");
    if (!compareVectors(expected.nonManifoldKeys, actual.nonManifoldKeys,
                        "nonManifoldKeys"))
        return false;
    if (!compareVectors(expected.boundaryKeys, actual.boundaryKeys,
                        "boundaryKeys"))
        return false;
    if (expected.loops.size() != actual.loops.size())
        return fail("loop count mismatch: " +
                    std::to_string(expected.loops.size()) + " vs " +
                    std::to_string(actual.loops.size()));
    for (size_t i = 0; i < expected.loops.size(); ++i) {
        const CanonicalLoop& a = expected.loops[i];
        const CanonicalLoop& b = actual.loops[i];
        if (a.closed != b.closed)
            return fail("loop " + std::to_string(i) + " closed flag mismatch");
        if (!compareVectors(a.vertices, b.vertices,
                            "loop " + std::to_string(i) + " vertices"))
            return false;
        if (!compareVectors(a.edgeKeys, b.edgeKeys,
                            "loop " + std::to_string(i) + " edgeKeys"))
            return false;
    }
    if (!compareVectors(expected.danglingVertices, actual.danglingVertices,
                        "danglingVertices"))
        return false;
    if (!compareVectors(expected.componentOfFace, actual.componentOfFace,
                        "componentOfFace"))
        return false;
    if (expected.shellCount != actual.shellCount)
        return fail("shellCount mismatch");
    if (!compareVectors(expected.shellOffset, actual.shellOffset,
                        "shellOffset"))
        return false;
    if (!compareVectors(expected.shellFaces, actual.shellFaces,
                        "shellFaces"))
        return false;
    if (!compareVectors(expected.shellClosed, actual.shellClosed,
                        "shellClosed"))
        return false;
    if (!compareVectors(expected.shellHasNonManifold,
                        actual.shellHasNonManifold, "shellHasNonManifold"))
        return false;
    if (!compareVectors(expected.closedShellIds, actual.closedShellIds,
                        "closedShellIds"))
        return false;
    if (expected.issues.size() != actual.issues.size())
        return fail("issue count mismatch");
    for (size_t i = 0; i < expected.issues.size(); ++i) {
        const FaceIssue& a = expected.issues[i];
        const FaceIssue& b = actual.issues[i];
        if (a.face != b.face || a.code != b.code || a.slot != b.slot ||
            a.index != b.index) {
            return fail("issue " + std::to_string(i) + " mismatch");
        }
    }
    return true;
}

} // namespace mt
