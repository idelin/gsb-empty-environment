#include "gsb/gsb_boolean.hpp"

#include <atomic>
#include <chrono>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <queue>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace gsb {

using std::max;
using std::min;

const char* statusName(Status status) {
    switch (status) {
        case Status::Ok: return "ok";
        case Status::InvalidArgument: return "invalid argument";
        case Status::NonFiniteCoordinate: return "non-finite coordinate";
        case Status::DegenerateTriangle: return "degenerate triangle";
        case Status::EdgeNotClosed: return "edge is not closed";
        case Status::NonManifoldEdge: return "non-manifold edge";
        case Status::InconsistentOrientation: return "inconsistent triangle orientation";
        case Status::NonManifoldVertex: return "non-manifold vertex";
        case Status::DisconnectedVertexContact: return "separate components share a vertex";
        case Status::CapacityExceeded: return "workspace capacity exceeded";
        case Status::InvalidResultTopology: return "invalid result topology";
        case Status::InternalError: return "internal error";
    }
    return "unknown status";
}

bool isOk(Status status) { return status == Status::Ok; }

namespace {

using LD = long double;

struct R3 {
    LD x = 0, y = 0, z = 0;
};

R3 operator+(const R3& a, const R3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
R3 operator-(const R3& a, const R3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
R3 operator*(const R3& a, LD s) { return {a.x * s, a.y * s, a.z * s}; }

LD dot3(const R3& a, const R3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
R3 cross3(const R3& a, const R3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
LD length3(const R3& a) { return sqrtl(dot3(a, a)); }
R3 normalized3(const R3& a) {
    LD len = length3(a);
    if (!(len > 0) || !isfinite((double)len)) return {0, 0, 0};
    return a * (1.0L / len);
}
R3 fromDouble(const Vec3& v) { return {(LD)v.x, (LD)v.y, (LD)v.z}; }
Vec3 toDouble(const R3& v) {
    return {(double)v.x, (double)v.y, (double)v.z};
}

bool finiteVec3(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

LD coordinateScale(const Mesh& mesh) {
    LD scale = 1.0L;
    for (const Vec3& v : mesh.vertices) {
        scale = max(scale, fabsl((LD)v.x));
        scale = max(scale, fabsl((LD)v.y));
        scale = max(scale, fabsl((LD)v.z));
    }
    return scale;
}

void kahanAdd(LD& sum, LD& compensation, LD value) {
    LD adjusted = value - compensation;
    LD next = sum + adjusted;
    compensation = (next - sum) - adjusted;
    sum = next;
}

struct Dsu {
    std::vector<uint32_t> parent;
    std::vector<uint32_t> size;
    explicit Dsu(uint32_t n = 0) : parent(n), size(n, 1) {
        for (uint32_t i = 0; i < n; ++i) parent[i] = i;
    }
    void reset(uint32_t n) {
        parent.resize(n);
        size.assign(n, 1);
        for (uint32_t i = 0; i < n; ++i) parent[i] = i;
    }
    uint32_t find(uint32_t x) {
        uint32_t root = x;
        while (parent[root] != root) root = parent[root];
        while (parent[x] != x) {
            uint32_t next = parent[x];
            parent[x] = root;
            x = next;
        }
        return root;
    }
    void unite(uint32_t a, uint32_t b) {
        a = find(a);
        b = find(b);
        if (a == b) return;
        if (size[a] < size[b]) std::swap(a, b);
        parent[b] = a;
        size[a] += size[b];
    }
};

uint64_t edgeKey(uint32_t a, uint32_t b) {
    if (a > b) std::swap(a, b);
    return (uint64_t(a) << 32) | uint64_t(b);
}

void addPoint(Workspace& ws, const Vec3& p, uint32_t& id) {
    if (ws.pointPool.size() >= std::numeric_limits<uint32_t>::max()) {
        id = GSB_INVALID_ID;
        return;
    }
    id = uint32_t(ws.pointPool.size());
    ws.pointPool.push_back(p);
}

uint32_t addPoint(Workspace& ws, const Vec3& p) {
    uint32_t id = GSB_INVALID_ID;
    addPoint(ws, p, id);
    return id;
}

void buildBvh(const Mesh& mesh, Workspace::Bvh& bvh) {
    bvh.clear();
    const uint32_t faceCount = uint32_t(mesh.triangles.size());
    if (faceCount == 0) return;
    bvh.nodes.reserve(size_t(2) * faceCount - 1);
    bvh.order.resize(faceCount);
    for (uint32_t i = 0; i < faceCount; ++i) bvh.order[i] = i;

    const uint32_t leafBit = 0x80000000u;
    auto triangleBounds = [&](uint32_t tri, Vec3& mn, Vec3& mx) {
        const auto& t = mesh.triangles[tri];
        const Vec3& a = mesh.vertices[t[0]];
        const Vec3& b = mesh.vertices[t[1]];
        const Vec3& c = mesh.vertices[t[2]];
        mn.x = std::min(a.x, std::min(b.x, c.x));
        mn.y = std::min(a.y, std::min(b.y, c.y));
        mn.z = std::min(a.z, std::min(b.z, c.z));
        mx.x = std::max(a.x, std::max(b.x, c.x));
        mx.y = std::max(a.y, std::max(b.y, c.y));
        mx.z = std::max(a.z, std::max(b.z, c.z));
    };

    auto build = [&](auto&& self, uint32_t lo, uint32_t hi) -> uint32_t {
        const uint32_t nodeIndex = uint32_t(bvh.nodes.size());
        bvh.nodes.push_back(Workspace::BvhNode{});
        Vec3 mn{std::numeric_limits<double>::infinity(),
                std::numeric_limits<double>::infinity(),
                std::numeric_limits<double>::infinity()};
        Vec3 mx{-std::numeric_limits<double>::infinity(),
                -std::numeric_limits<double>::infinity(),
                -std::numeric_limits<double>::infinity()};
        for (uint32_t k = lo; k < hi; ++k) {
            Vec3 tmn, tmx;
            triangleBounds(bvh.order[k], tmn, tmx);
            mn.x = std::min(mn.x, tmn.x); mn.y = std::min(mn.y, tmn.y); mn.z = std::min(mn.z, tmn.z);
            mx.x = std::max(mx.x, tmx.x); mx.y = std::max(mx.y, tmx.y); mx.z = std::max(mx.z, tmx.z);
        }
        bvh.nodes[nodeIndex].mn = mn;
        bvh.nodes[nodeIndex].mx = mx;

        if (hi - lo == 1) {
            bvh.nodes[nodeIndex].child0 = leafBit | bvh.order[lo];
            bvh.nodes[nodeIndex].child1 = 0;
            return nodeIndex;
        }

        Vec3 centroidMin{std::numeric_limits<double>::infinity(),
                         std::numeric_limits<double>::infinity(),
                         std::numeric_limits<double>::infinity()};
        Vec3 centroidMax{-std::numeric_limits<double>::infinity(),
                         -std::numeric_limits<double>::infinity(),
                         -std::numeric_limits<double>::infinity()};
        for (uint32_t k = lo; k < hi; ++k) {
            const auto& t = mesh.triangles[bvh.order[k]];
            double cx = (mesh.vertices[t[0]].x + mesh.vertices[t[1]].x + mesh.vertices[t[2]].x) / 3.0;
            double cy = (mesh.vertices[t[0]].y + mesh.vertices[t[1]].y + mesh.vertices[t[2]].y) / 3.0;
            double cz = (mesh.vertices[t[0]].z + mesh.vertices[t[1]].z + mesh.vertices[t[2]].z) / 3.0;
            centroidMin.x = std::min(centroidMin.x, cx); centroidMin.y = std::min(centroidMin.y, cy); centroidMin.z = std::min(centroidMin.z, cz);
            centroidMax.x = std::max(centroidMax.x, cx); centroidMax.y = std::max(centroidMax.y, cy); centroidMax.z = std::max(centroidMax.z, cz);
        }
        double rx = centroidMax.x - centroidMin.x;
        double ry = centroidMax.y - centroidMin.y;
        double rz = centroidMax.z - centroidMin.z;
        uint32_t axis = (rx >= ry && rx >= rz) ? 0 : (ry >= rz ? 1 : 2);
        const uint32_t mid = lo + (hi - lo) / 2;
        std::nth_element(bvh.order.begin() + lo, bvh.order.begin() + mid,
                         bvh.order.begin() + hi, [&](uint32_t lhs, uint32_t rhs) {
                             const auto& tl = mesh.triangles[lhs];
                             const auto& tr = mesh.triangles[rhs];
                             double cl = 0, cr = 0;
                             if (axis == 0) {
                                 cl = (mesh.vertices[tl[0]].x + mesh.vertices[tl[1]].x + mesh.vertices[tl[2]].x) / 3.0;
                                 cr = (mesh.vertices[tr[0]].x + mesh.vertices[tr[1]].x + mesh.vertices[tr[2]].x) / 3.0;
                             } else if (axis == 1) {
                                 cl = (mesh.vertices[tl[0]].y + mesh.vertices[tl[1]].y + mesh.vertices[tl[2]].y) / 3.0;
                                 cr = (mesh.vertices[tr[0]].y + mesh.vertices[tr[1]].y + mesh.vertices[tr[2]].y) / 3.0;
                             } else {
                                 cl = (mesh.vertices[tl[0]].z + mesh.vertices[tl[1]].z + mesh.vertices[tl[2]].z) / 3.0;
                                 cr = (mesh.vertices[tr[0]].z + mesh.vertices[tr[1]].z + mesh.vertices[tr[2]].z) / 3.0;
                             }
                             if (cl != cr) return cl < cr;
                             return lhs < rhs;
                         });
        uint32_t left = self(self, lo, mid);
        uint32_t right = self(self, mid, hi);
        bvh.nodes[nodeIndex].child0 = left;
        bvh.nodes[nodeIndex].child1 = right;
        return nodeIndex;
    };
    build(build, 0, faceCount);
}

bool aabbOverlap(const Vec3& amin, const Vec3& amax, const Vec3& bmin, const Vec3& bmax) {
    return amin.x <= bmax.x && amax.x >= bmin.x &&
           amin.y <= bmax.y && amax.y >= bmin.y &&
           amin.z <= bmax.z && amax.z >= bmin.z;
}

} // namespace

Metrics computeMetrics(const Mesh& mesh) {
    Metrics result;
    result.vertexCount = uint32_t(mesh.vertices.size());
    result.triangleCount = uint32_t(mesh.triangles.size());
    LD volumeSum = 0, volumeComp = 0;
    LD areaSum = 0, areaComp = 0;
    for (const auto& tri : mesh.triangles) {
        if (tri[0] >= mesh.vertices.size() || tri[1] >= mesh.vertices.size() ||
            tri[2] >= mesh.vertices.size()) continue;
        R3 a = fromDouble(mesh.vertices[tri[0]]);
        R3 b = fromDouble(mesh.vertices[tri[1]]);
        R3 c = fromDouble(mesh.vertices[tri[2]]);
        R3 cr = cross3(b - a, c - a);
        kahanAdd(volumeSum, volumeComp, dot3(a, cr) / 6.0L);
        kahanAdd(areaSum, areaComp, length3(cr) * 0.5L);
    }
    result.volume = (double)volumeSum;
    result.area = (double)areaSum;
    return result;
}

void Workspace::clearRun() {
    pointPool.clear();
    pointRemap.clear();
    dsuParent.clear();
    sortOrder.clear();
    cellKeys.clear();
    cellOrder.clear();
    groupStart.clear();
    usedPoint.clear();
    bvhA.clear();
    bvhB.clear();
    queryStack.clear();
    lineSeeds.clear();
    for (auto& values : seedsByTriangle) values.clear();
    contacts.clear();
    for (auto& values : contactsByTriangle) values.clear();
    candidates.clear();
    outputEdges.clear();
    outputEdgeOrder.clear();
    keptTriangles.clear();
    mergeRoot.clear();
    mergeQueue.clear();
    loopVertices.clear();
    loopOrientation.clear();
    edgeRedundant.clear();
    mergeTriangles.clear();
    boundaryVisit.clear();
}

size_t Workspace::approximateBytes() const {
    size_t total = sizeof(Workspace);
    auto account = [&](const auto& container) {
        total += container.capacity() * sizeof(typename std::remove_reference<decltype(container)>::type::value_type);
    };
    account(pointPool); account(pointRemap); account(dsuParent); account(sortOrder);
    account(cellKeys); account(cellOrder); account(groupStart); account(usedPoint);
    account(bvhA.nodes); account(bvhA.order); account(bvhA.stack);
    account(bvhB.nodes); account(bvhB.order); account(bvhB.stack);
    account(queryStack); account(lineSeeds); account(contacts); account(candidates);
    account(outputEdges); account(outputEdgeOrder); account(keptTriangles);
    account(mergeRoot); account(mergeQueue); account(loopVertices);
    account(loopOrientation); account(edgeRedundant); account(mergeTriangles);
    account(boundaryVisit);
    for (const auto& list : seedsByTriangle) total += list.capacity() * sizeof(uint32_t);
    for (const auto& list : contactsByTriangle) total += list.capacity() * sizeof(uint32_t);
    return total;
}

} // namespace gsb

namespace gsb {
namespace impl {

using LD = long double;

struct P2 {
    LD x = 0;
    LD y = 0;
};

P2 operator+(const P2& a, const P2& b) { return {a.x + b.x, a.y + b.y}; }
P2 operator-(const P2& a, const P2& b) { return {a.x - b.x, a.y - b.y}; }
P2 operator*(const P2& a, LD s) { return {a.x * s, a.y * s}; }
LD dot2(const P2& a, const P2& b) { return a.x * b.x + a.y * b.y; }
LD cross2(const P2& a, const P2& b) { return a.x * b.y - a.y * b.x; }
LD length2(const P2& a) { return sqrtl(dot2(a, a)); }
LD distance2(const P2& a, const P2& b) { return length2(a - b); }

struct L2 {
    LD a = 0, b = 0, c = 0;
};

L2 lineThrough(const P2& p, const P2& q) {
    LD dx = q.x - p.x;
    LD dy = q.y - p.y;
    LD len = sqrtl(dx * dx + dy * dy);
    if (!(len > 0) || !isfinite((double)len)) return {};
    L2 line{-dy / len, dx / len, 0};
    line.c = -(line.a * p.x + line.b * p.y);
    if (line.a < 0 || (line.a == 0 && line.b < 0)) {
        line.a = -line.a;
        line.b = -line.b;
        line.c = -line.c;
    }
    return line;
}

LD lineValue(const L2& line, const P2& p) { return line.a * p.x + line.b * p.y + line.c; }

bool sameLine(const L2& a, const L2& b, LD distanceTolerance) {
    if (fabsl(a.a * b.b - a.b * b.a) > 1.0e-15L) return false;
    return fabsl(a.c - b.c) <= distanceTolerance;
}

LD signedArea2(const std::vector<P2>& polygon) {
    LD area = 0;
    for (size_t i = 0; i < polygon.size(); ++i) {
        const P2& p = polygon[i];
        const P2& q = polygon[(i + 1) % polygon.size()];
        area += p.x * q.y - p.y * q.x;
    }
    return area;
}

std::vector<P2> cleanPolygon(std::vector<P2> polygon, LD distanceEps) {
    std::vector<P2> result;
    result.reserve(polygon.size());
    for (const P2& p : polygon) {
        if (result.empty() || distance2(result.back(), p) > distanceEps) result.push_back(p);
    }
    while (result.size() > 2 && distance2(result.front(), result.back()) <= distanceEps) result.pop_back();
    if (result.size() == 2 && distance2(result[0], result[1]) <= distanceEps) result.clear();
    return result;
}

void splitByLine(const std::vector<P2>& polygon, const L2& line, LD eps,
                 std::vector<P2>& positive, std::vector<P2>& negative) {
    for (size_t i = 0; i < polygon.size(); ++i) {
        const P2& s = polygon[i];
        const P2& e = polygon[(i + 1) % polygon.size()];
        LD fs = lineValue(line, s);
        LD fe = lineValue(line, e);
        bool positiveS = fs >= -eps;
        bool positiveE = fe >= -eps;
        if (positiveE) {
            if (!positiveS) {
                LD t = fs / (fs - fe);
                positive.push_back(s + (e - s) * t);
            }
            positive.push_back(e);
        } else if (positiveS) {
            LD t = fs / (fs - fe);
            positive.push_back(s + (e - s) * t);
        }
        bool negativeS = fs <= eps;
        bool negativeE = fe <= eps;
        if (negativeE) {
            if (!negativeS) {
                LD t = fs / (fs - fe);
                negative.push_back(s + (e - s) * t);
            }
            negative.push_back(e);
        } else if (negativeS) {
            LD t = fs / (fs - fe);
            negative.push_back(s + (e - s) * t);
        }
    }
}

std::vector<P2> clipConvexPolygon(const std::vector<P2>& subject,
                                 const std::vector<P2>& clip, LD eps) {
    std::vector<P2> output = subject;
    for (size_t edge = 0; edge < clip.size(); ++edge) {
        P2 a = clip[edge];
        P2 b = clip[(edge + 1) % clip.size()];
        LD ex = b.x - a.x;
        LD ey = b.y - a.y;
        auto side = [&](const P2& p) { return ex * (p.y - a.y) - ey * (p.x - a.x); };
        std::vector<P2> input;
        input.swap(output);
        output.clear();
        for (size_t i = 0; i < input.size(); ++i) {
            const P2& s = input[i];
            const P2& e = input[(i + 1) % input.size()];
            LD ss = side(s);
            LD se = side(e);
            bool sin = ss >= -eps;
            bool ein = se >= -eps;
            if (ein) {
                if (!sin) {
                    LD t = ss / (ss - se);
                    output.push_back(s + (e - s) * t);
                }
                output.push_back(e);
            } else if (sin) {
                LD t = ss / (ss - se);
                output.push_back(s + (e - s) * t);
            }
        }
        output = cleanPolygon(std::move(output), eps);
        if (output.empty()) break;
    }
    return output;
}

void processTrianglePair(const Mesh& meshA, const Mesh& meshB, uint32_t triangleA,
                         uint32_t triangleB, uint32_t offsetB, Workspace& ws,
                         uint32_t pairId, LD scale, const EngineConfig& config) {
    const auto& ta = meshA.triangles[triangleA];
    const auto& tb = meshB.triangles[triangleB];
    R3 a[3] = {fromDouble(meshA.vertices[ta[0]]), fromDouble(meshA.vertices[ta[1]]),
               fromDouble(meshA.vertices[ta[2]])};
    R3 b[3] = {fromDouble(meshB.vertices[tb[0]]), fromDouble(meshB.vertices[tb[1]]),
               fromDouble(meshB.vertices[tb[2]])};
    R3 normalAUnscaled = cross3(a[1] - a[0], a[2] - a[0]);
    R3 normalBUnscaled = cross3(b[1] - b[0], b[2] - b[0]);
    if (!(length3(normalAUnscaled) > 0) || !(length3(normalBUnscaled) > 0)) return;
    R3 normalA = normalized3(normalAUnscaled);
    R3 normalBOriginal = normalized3(normalBUnscaled);

    LD normalParallelError = length3(cross3(normalA, normalBOriginal));
    LD planeTolerance = (LD)config.planeTolerance * max(1.0L, scale);
    if (normalParallelError <= 1.0e-14L) {
        R3 normalB = normalBOriginal;
        LD dB = dot3(normalB, b[0]);
        int orientationSign = dot3(normalA, normalBOriginal) >= 0 ? 1 : -1;
        if (orientationSign < 0) {
            normalB = normalB * -1.0L;
            dB = -dB;
        }
        LD dA = dot3(normalA, a[0]);
        if (fabsl(dA - dB) <= planeTolerance) {
            ++ws.pairCoplanar;
            int chosenEdge = 0;
            LD bestLength = 0;
            R3 edges[3] = {a[1] - a[0], a[2] - a[1], a[0] - a[2]};
            for (int e = 0; e < 3; ++e) {
                LD len = length3(edges[e]);
                if (len > bestLength) { bestLength = len; chosenEdge = e; }
            }
            if (!(bestLength > 0)) return;
            R3 u = normalized3(edges[chosenEdge]);
            R3 v = normalized3(cross3(normalA, u));
            R3 origin = a[0];
            auto map2 = [&](const R3& p) {
                R3 d = p - origin;
                return P2{dot3(d, u), dot3(d, v)};
            };
            std::vector<P2> polyA = {map2(a[0]), map2(a[1]), map2(a[2])};
            std::vector<P2> polyB = {map2(b[0]), map2(b[1]), map2(b[2])};
            if (signedArea2(polyA) < 0) std::reverse(polyA.begin(), polyA.end());
            if (signedArea2(polyB) < 0) std::reverse(polyB.begin(), polyB.end());
            LD clipEps = 1.0e-15L * scale * scale;
            std::vector<P2> overlap = clipConvexPolygon(polyA, polyB, clipEps);
            overlap = cleanPolygon(std::move(overlap), 1.0e-15L * scale);
            if (overlap.size() < 2) return;
            std::array<uint32_t, 8> ids{};
            uint8_t count = uint8_t(std::min<size_t>(overlap.size(), 8));
            for (uint8_t i = 0; i < count; ++i) {
                const P2& q = overlap[i];
                R3 q3 = origin + u * q.x + v * q.y;
                ids[i] = addPoint(ws, toDouble(q3));
            }
            Workspace::ContactRec contact;
            contact.triangleA = triangleA;
            contact.triangleB = offsetB + triangleB;
            contact.orientationSign = int8_t(orientationSign);
            contact.polygonCount = count;
            for (uint8_t i = 0; i < count; ++i) contact.polygonIds[i] = ids[i];
            uint32_t contactId = uint32_t(ws.contacts.size());
            ws.contacts.push_back(contact);
            ws.contactsByTriangle[triangleA].push_back(contactId);
            ws.contactsByTriangle[offsetB + triangleB].push_back(contactId);

            for (uint8_t i = 0; i < count; ++i) {
                uint8_t j = uint8_t((i + 1) % count);
                if (ids[i] == ids[j]) continue;
                uint32_t seedA = uint32_t(ws.lineSeeds.size());
                ws.lineSeeds.push_back({triangleA, ids[i], ids[j], pairId});
                ws.seedsByTriangle[triangleA].push_back(seedA);
                uint32_t seedB = uint32_t(ws.lineSeeds.size());
                ws.lineSeeds.push_back({offsetB + triangleB, ids[i], ids[j], pairId});
                ws.seedsByTriangle[offsetB + triangleB].push_back(seedB);
            }
            return;
        }
    }

    R3 intersectionDirection = normalized3(cross3(normalA, normalBOriginal));
    LD crossLength = length3(cross3(normalA, normalBOriginal));
    if (!(crossLength > 1.0e-18L)) return;
    LD planeConstantA = dot3(normalA, a[0]);
    LD planeConstantB = dot3(normalBOriginal, b[0]);
    LD normalDot = dot3(normalA, normalBOriginal);
    LD denominator = 1.0L - normalDot * normalDot;
    if (denominator <= 1.0e-30L) return;
    LD alpha = (planeConstantA - normalDot * planeConstantB) / denominator;
    LD beta = (planeConstantB - normalDot * planeConstantA) / denominator;
    R3 linePoint = normalA * alpha + normalBOriginal * beta;
    R3 lineDirection = intersectionDirection;

    auto intervalForTriangle = [&](const R3 verts[3], const R3& planeNormal) {
        R3 inPlaneNormal = normalized3(cross3(planeNormal, lineDirection));
        LD t[3], side[3];
        for (int i = 0; i < 3; ++i) {
            R3 relative = verts[i] - linePoint;
            t[i] = dot3(relative, lineDirection);
            side[i] = dot3(relative, inPlaneNormal);
        }
        std::vector<LD> crossings;
        LD sideEps = 1.0e-18L * max(1.0L, scale);
        R3 edges[3] = {verts[1] - verts[0], verts[2] - verts[1], verts[0] - verts[2]};
        (void)edges;
        for (int e = 0; e < 3; ++e) {
            int i = e;
            int j = (e + 1) % 3;
            if (fabsl(side[i]) <= sideEps) crossings.push_back(t[i]);
            if (fabsl(side[j]) <= sideEps) crossings.push_back(t[j]);
            if (side[i] * side[j] < 0.0L) {
                crossings.push_back(t[i] + (t[j] - t[i]) * side[i] / (side[i] - side[j]));
            }
        }
        if (crossings.empty()) return std::make_pair(LD(0), LD(-1));
        auto range = std::minmax_element(crossings.begin(), crossings.end());
        return std::make_pair(*range.first, *range.second);
    };

    auto intervalA = intervalForTriangle(a, normalA);
    auto intervalB = intervalForTriangle(b, normalBOriginal);
    if (intervalA.second < intervalA.first || intervalB.second < intervalB.first) return;
    LD low = max(intervalA.first, intervalB.first);
    LD high = min(intervalA.second, intervalB.second);
    LD overlapTolerance = (LD)config.intersectionTolerance * max(1.0L, scale);
    if (high < low - overlapTolerance) return;
    if (high < low) std::swap(low, high);
    LD segmentLength = high - low;
    LD pointEps = 1.0e-15L * max(1.0L, scale);
    if (segmentLength <= pointEps) {
        ++ws.pairSegments;
        R3 q = linePoint + lineDirection * ((low + high) * 0.5L);
        uint32_t id = addPoint(ws, toDouble(q));
        uint32_t seedA = uint32_t(ws.lineSeeds.size());
        ws.lineSeeds.push_back({triangleA, id, id, pairId});
        ws.seedsByTriangle[triangleA].push_back(seedA);
        uint32_t seedB = uint32_t(ws.lineSeeds.size());
        ws.lineSeeds.push_back({offsetB + triangleB, id, id, pairId});
        ws.seedsByTriangle[offsetB + triangleB].push_back(seedB);
        return;
    }
    ++ws.pairSegments;
    R3 q0 = linePoint + lineDirection * low;
    R3 q1 = linePoint + lineDirection * high;
    uint32_t id0 = addPoint(ws, toDouble(q0));
    uint32_t id1 = addPoint(ws, toDouble(q1));
    uint32_t seedA = uint32_t(ws.lineSeeds.size());
    ws.lineSeeds.push_back({triangleA, id0, id1, pairId});
    ws.seedsByTriangle[triangleA].push_back(seedA);
    uint32_t seedB = uint32_t(ws.lineSeeds.size());
    ws.lineSeeds.push_back({offsetB + triangleB, id0, id1, pairId});
    ws.seedsByTriangle[offsetB + triangleB].push_back(seedB);
}

Status weldPointPool(Workspace& ws, double weldDistance) {
    uint32_t count = uint32_t(ws.pointPool.size());
    if (count == 0) return Status::Ok;
    ws.dsuParent.resize(count);
    ws.sortOrder.assign(count, 0);
    for (uint32_t i = 0; i < count; ++i) ws.dsuParent[i] = i;
    auto findRoot = [&](uint32_t x) {
        uint32_t root = x;
        while (ws.dsuParent[root] != root) root = ws.dsuParent[root];
        while (ws.dsuParent[x] != x) {
            uint32_t next = ws.dsuParent[x];
            ws.dsuParent[x] = root;
            x = next;
        }
        return root;
    };
    auto unite = [&](uint32_t x, uint32_t y) {
        x = findRoot(x); y = findRoot(y);
        if (x == y) return;
        if (ws.sortOrder[x] < ws.sortOrder[y]) std::swap(x, y);
        ws.dsuParent[y] = x;
        if (ws.sortOrder[x] == ws.sortOrder[y]) ++ws.sortOrder[x];
    };

    LD cellSize = max(LD(1.0e-18), LD(weldDistance) * 0.5L);
    ws.cellKeys.resize(count);
    ws.cellOrder.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        const Vec3& p = ws.pointPool[i];
        int64_t cx = (int64_t)floorl((LD)p.x / cellSize);
        int64_t cy = (int64_t)floorl((LD)p.y / cellSize);
        int64_t cz = (int64_t)floorl((LD)p.z / cellSize);
        ws.cellKeys[i] = {cx, cy, cz};
        ws.cellOrder[i] = i;
    }
    std::sort(ws.cellOrder.begin(), ws.cellOrder.end(), [&](uint32_t lhs, uint32_t rhs) {
        const auto& a = ws.cellKeys[lhs];
        const auto& b = ws.cellKeys[rhs];
        if (a[0] != b[0]) return a[0] < b[0];
        if (a[1] != b[1]) return a[1] < b[1];
        return a[2] < b[2];
    });
    ws.groupStart.clear();
    for (uint32_t pos = 0; pos < count;) {
        uint32_t start = pos;
        const auto& key = ws.cellKeys[ws.cellOrder[pos]];
        ++pos;
        while (pos < count && ws.cellKeys[ws.cellOrder[pos]] == key) ++pos;
        ws.groupStart.push_back(start);
        for (uint32_t k = start + 1; k < pos; ++k)
            unite(ws.cellOrder[start], ws.cellOrder[k]);
    }
    uint32_t groupCount = uint32_t(ws.groupStart.size());
    auto groupKey = [&](uint32_t group) -> const std::array<int64_t, 3>& {
        return ws.cellKeys[ws.cellOrder[ws.groupStart[group]]];
    };
    auto findGroup = [&](const std::array<int64_t, 3>& key) -> int32_t {
        uint32_t low = 0, high = groupCount;
        while (low < high) {
            uint32_t mid = low + (high - low) / 2;
            const auto& candidate = groupKey(mid);
            if (candidate < key) low = mid + 1;
            else high = mid;
        }
        if (low < groupCount && groupKey(low) == key) return int32_t(low);
        return -1;
    };
    LD weldSquared = LD(weldDistance) * LD(weldDistance);
    for (uint32_t g = 0; g < groupCount; ++g) {
        const auto& key = groupKey(g);
        for (int dx = -1; dx <= 1; ++dx)
        for (int dy = -1; dy <= 1; ++dy)
        for (int dz = -1; dz <= 1; ++dz) {
            std::array<int64_t, 3> target{key[0] + dx, key[1] + dy, key[2] + dz};
            int32_t h = findGroup(target);
            if (h < 0 || uint32_t(h) <= g) continue;
            uint32_t gs = ws.groupStart[g];
            uint32_t ge = (g + 1 < groupCount ? ws.groupStart[g + 1] : count);
            uint32_t hs = ws.groupStart[uint32_t(h)];
            uint32_t he = (uint32_t(h) + 1 < groupCount ? ws.groupStart[uint32_t(h) + 1] : count);
            for (uint32_t pa = gs; pa < ge; ++pa) {
                uint32_t ia = ws.cellOrder[pa];
                const Vec3& a = ws.pointPool[ia];
                for (uint32_t pb = hs; pb < he; ++pb) {
                    uint32_t ib = ws.cellOrder[pb];
                    const Vec3& b = ws.pointPool[ib];
                    LD dxv = LD(a.x - b.x), dyv = LD(a.y - b.y), dzv = LD(a.z - b.z);
                    if (dxv * dxv + dyv * dyv + dzv * dzv <= weldSquared) unite(ia, ib);
                }
            }
        }
    }
    ws.pointRemap.resize(count);
    for (uint32_t i = 0; i < count; ++i) ws.pointRemap[i] = findRoot(i);
    return Status::Ok;
}

struct MaterialVertex {
    P2 p;
    uint32_t poolId = GSB_INVALID_ID;
};

Status buildCandidates(const Mesh& meshA, const Mesh& meshB, Workspace& ws,
                        const EngineConfig& config) {
    uint32_t countA = uint32_t(meshA.triangles.size());
    uint32_t countB = uint32_t(meshB.triangles.size());
    uint32_t total = countA + countB;
    LD scale = max(coordinateScale(meshA), coordinateScale(meshB));
    for (uint32_t gid = 0; gid < total; ++gid) {
        const Mesh& mesh = gid < countA ? meshA : meshB;
        uint32_t local = gid < countA ? gid : gid - countA;
        const auto& tri = mesh.triangles[local];
        if (tri[0] >= mesh.vertices.size() || tri[1] >= mesh.vertices.size() ||
            tri[2] >= mesh.vertices.size()) return Status::InvalidArgument;
        R3 v0 = fromDouble(mesh.vertices[tri[0]]);
        R3 v1 = fromDouble(mesh.vertices[tri[1]]);
        R3 v2 = fromDouble(mesh.vertices[tri[2]]);
        R3 normalUnscaled = cross3(v1 - v0, v2 - v0);
        if (!(length3(normalUnscaled) > 0)) continue;
        R3 normal = normalized3(normalUnscaled);
        R3 edges[3] = {v1 - v0, v2 - v1, v0 - v2};
        int chosen = 0;
        LD bestLength = 0;
        for (int e = 0; e < 3; ++e) {
            LD len = length3(edges[e]);
            if (len > bestLength) { bestLength = len; chosen = e; }
        }
        if (!(bestLength > 0)) continue;
        R3 u = normalized3(edges[chosen]);
        R3 vAxis = normalized3(cross3(normal, u));
        R3 origin = v0;
        auto map2 = [&](const R3& p) {
            R3 d = p - origin;
            return P2{dot3(d, u), dot3(d, vAxis)};
        };
        auto map3 = [&](const P2& p) { return toDouble(origin + u * p.x + vAxis * p.y); };

        std::vector<P2> base = {map2(v0), map2(v1), map2(v2)};
        std::vector<L2> lines;
        std::vector<MaterialVertex> anchors;
        LD lineDedupTolerance = 1.0e-12L * max(1.0L, scale);
        for (uint32_t seedIndex : ws.seedsByTriangle[gid]) {
            const Workspace::LineSeed& seed = ws.lineSeeds[seedIndex];
            if (seed.node0 >= ws.pointPool.size() || seed.node1 >= ws.pointPool.size())
                return Status::InternalError;
            P2 q0 = map2(fromDouble(ws.pointPool[seed.node0]));
            anchors.push_back({q0, seed.node0});
            if (seed.node0 != seed.node1) {
                P2 q1 = map2(fromDouble(ws.pointPool[seed.node1]));
                anchors.push_back({q1, seed.node1});
                L2 line = lineThrough(q0, q1);
                bool duplicate = false;
                for (const L2& existing : lines) {
                    if (sameLine(existing, line, lineDedupTolerance)) { duplicate = true; break; }
                }
                if (!duplicate) lines.push_back(line);
            }
        }

        std::vector<std::vector<P2>> cells;
        cells.push_back(base);
        LD splitEps = 1.0e-14L * max(1.0L, scale);
        LD cleanEps = 1.0e-15L * max(1.0L, scale);
        for (const L2& line : lines) {
            std::vector<std::vector<P2>> next;
            next.reserve(cells.size() * 2 + 1);
            for (const std::vector<P2>& polygon : cells) {
                std::vector<P2> positive, negative;
                splitByLine(polygon, line, splitEps, positive, negative);
                positive = cleanPolygon(std::move(positive), cleanEps);
                negative = cleanPolygon(std::move(negative), cleanEps);
                if (fabsl(signedArea2(positive)) > 1.0e-24L * scale * scale)
                    next.push_back(std::move(positive));
                if (fabsl(signedArea2(negative)) > 1.0e-24L * scale * scale)
                    next.push_back(std::move(negative));
            }
            cells.swap(next);
            if (cells.size() > 4096) return Status::CapacityExceeded;
        }

        LD matchEps = 1.0e-11L * max(1.0L, scale);
        LD onLineEps = 1.0e-10L * max(1.0L, scale);
        for (const std::vector<P2>& cell : cells) {
            if (cell.size() < 3) continue;
            std::vector<MaterialVertex> polygon;
            polygon.reserve(cell.size() + anchors.size());
            for (const P2& p : cell) polygon.push_back({p, GSB_INVALID_ID});
            for (const MaterialVertex& anchor : anchors) {
                for (MaterialVertex& vertex : polygon) {
                    if (vertex.poolId == GSB_INVALID_ID &&
                        distance2(vertex.p, anchor.p) <= matchEps) {
                        vertex.poolId = anchor.poolId;
                        vertex.p = anchor.p;
                        break;
                    }
                }
            }

            std::vector<MaterialVertex> subdivided;
            subdivided.reserve(polygon.size() + anchors.size());
            for (size_t edge = 0; edge < polygon.size(); ++edge) {
                MaterialVertex start = polygon[edge];
                MaterialVertex end = polygon[(edge + 1) % polygon.size()];
                if (edge == 0) subdivided.push_back(start);
                P2 direction = end.p - start.p;
                LD lengthSquared = dot2(direction, direction);
                if (lengthSquared > 1.0e-30L) {
                    std::vector<std::pair<LD, MaterialVertex>> onEdge;
                    for (const MaterialVertex& anchor : anchors) {
                        LD t = dot2(anchor.p - start.p, direction) / lengthSquared;
                        if (t < -1.0e-12L || t > 1.000000000001L) continue;
                        LD perpendicular = fabsl(cross2(direction, anchor.p - start.p)) / sqrtl(lengthSquared);
                        if (perpendicular > onLineEps) continue;
                        t = max(0.0L, min(1.0L, t));
                        onEdge.push_back({t, anchor});
                    }
                    std::sort(onEdge.begin(), onEdge.end(),
                              [](const auto& lhs, const auto& rhs) { return lhs.first < rhs.first; });
                    for (const auto& entry : onEdge) {
                        LD t = entry.first;
                        const MaterialVertex& anchor = entry.second;
                        if (t <= 1.0e-12L) {
                            if (!subdivided.empty()) {
                                subdivided.back().poolId = anchor.poolId;
                                subdivided.back().p = anchor.p;
                            }
                            continue;
                        }
                        if (t >= 1.0L - 1.0e-12L) {
                            end.poolId = anchor.poolId;
                            end.p = anchor.p;
                            continue;
                        }
                        subdivided.push_back(anchor);
                    }
                }
                if (subdivided.empty() || distance2(subdivided.back().p, end.p) > cleanEps) {
                    subdivided.push_back(end);
                } else if (end.poolId != GSB_INVALID_ID) {
                    subdivided.back().poolId = end.poolId;
                }
            }
            std::vector<MaterialVertex> cleaned;
            for (const MaterialVertex& vertex : subdivided) {
                if (cleaned.empty() || distance2(cleaned.back().p, vertex.p) > cleanEps)
                    cleaned.push_back(vertex);
            }
            while (cleaned.size() > 3 && distance2(cleaned.front().p, cleaned.back().p) <= cleanEps)
                cleaned.pop_back();
            if (cleaned.size() < 3) continue;
            if (signedArea2([&] { std::vector<P2> p; for (auto& v : cleaned) p.push_back(v.p); return p; }()) < 0)
                std::reverse(cleaned.begin(), cleaned.end());
            for (MaterialVertex& vertex : cleaned) {
                if (vertex.poolId == GSB_INVALID_ID)
                    vertex.poolId = addPoint(ws, map3(vertex.p));
                if (vertex.poolId == GSB_INVALID_ID) return Status::CapacityExceeded;
            }
            for (size_t fan = 1; fan + 1 < cleaned.size(); ++fan) {
                std::array<uint32_t, 3> ids{cleaned[0].poolId, cleaned[fan].poolId, cleaned[fan + 1].poolId};
                if (ids[0] == ids[1] || ids[1] == ids[2] || ids[0] == ids[2]) continue;
                R3 p0 = fromDouble(ws.pointPool[ids[0]]);
                R3 p1 = fromDouble(ws.pointPool[ids[1]]);
                R3 p2 = fromDouble(ws.pointPool[ids[2]]);
                if (fabsl(length3(cross3(p1 - p0, p2 - p0))) <= 1.0e-24L * scale * scale) continue;
                Workspace::Candidate candidate;
                candidate.sourceGid = gid;
                candidate.vertex = ids;
                candidate.representative = toDouble((p0 + p1 + p2) * (1.0L / 3.0L));
                ws.candidates.push_back(candidate);
                if (ws.candidates.size() > config.maxFragments) return Status::CapacityExceeded;
            }
        }
    }
    return Status::Ok;
}

} // namespace impl
} // namespace gsb

namespace gsb {
namespace impl {

Status classifyCandidates(const Mesh& meshA, const Mesh& meshB, Workspace& ws,
                          const EngineConfig& config);
Status mergeCoplanarPatches(Workspace& ws, Mesh& output);
void selectCandidate(const Workspace::Candidate& candidate, BooleanOp operation,
                     bool sideA, bool& keep, bool& flip);

} // namespace impl
} // namespace gsb

namespace gsb {

namespace {

Status copyMeshReuse(const Mesh& source, Mesh& target, Metrics& metrics) {
    target.vertices.clear();
    target.triangles.clear();
    target.vertices.reserve(source.vertices.size());
    target.triangles.reserve(source.triangles.size());
    target.vertices.insert(target.vertices.end(), source.vertices.begin(), source.vertices.end());
    target.triangles.insert(target.triangles.end(), source.triangles.begin(), source.triangles.end());
    metrics = computeMetrics(target);
    return Status::Ok;
}

void splitSharedComponentVertices(Mesh& mesh) {
    uint32_t faceCount = uint32_t(mesh.triangles.size());
    uint32_t vertexCount = uint32_t(mesh.vertices.size());
    if (faceCount == 0 || vertexCount == 0) return;
    std::vector<uint64_t> keys;
    keys.reserve(size_t(faceCount) * 3);
    for (uint32_t tri = 0; tri < faceCount; ++tri)
        for (uint32_t local = 0; local < 3; ++local)
            keys.push_back(edgeKey(mesh.triangles[tri][local],
                                   mesh.triangles[tri][(local + 1) % 3]));
    std::sort(keys.begin(), keys.end());
    Dsu dsu(faceCount);
    for (size_t i = 0; i + 1 < keys.size();) {
        size_t j = i + 1;
        while (j < keys.size() && keys[j] == keys[i]) ++j;
        if (j - i == 2) {
            // Keys are only sorted values here; recover triangle incidence through
            // a second lightweight pass below is unnecessary because edge topology
            // is reconstructed by validateMesh. Component splitting uses vertex
            // co-occurrence through edge adjacency built from triangle records.
        }
        i = j;
    }

    struct EdgeUse { uint64_t key; uint32_t tri; uint32_t local; };
    std::vector<EdgeUse> edgeUses;
    edgeUses.reserve(size_t(faceCount) * 3);
    for (uint32_t tri = 0; tri < faceCount; ++tri) {
        for (uint32_t local = 0; local < 3; ++local) {
            uint32_t a = mesh.triangles[tri][local];
            uint32_t b = mesh.triangles[tri][(local + 1) % 3];
            edgeUses.push_back({edgeKey(a, b), tri, local});
        }
    }
    std::sort(edgeUses.begin(), edgeUses.end(), [](const EdgeUse& a, const EdgeUse& b) {
        return a.key < b.key;
    });
    for (size_t i = 0; i < edgeUses.size();) {
        size_t j = i + 1;
        while (j < edgeUses.size() && edgeUses[j].key == edgeUses[i].key) ++j;
        if (j - i == 2) dsu.unite(edgeUses[i].tri, edgeUses[i + 1].tri);
        i = j;
    }

    std::vector<uint32_t> owner(vertexCount, UINT32_MAX);
    std::vector<uint8_t> shared(vertexCount, 0);
    for (uint32_t tri = 0; tri < faceCount; ++tri) {
        uint32_t root = dsu.find(tri);
        for (uint32_t corner = 0; corner < 3; ++corner) {
            uint32_t vertex = mesh.triangles[tri][corner];
            if (vertex >= vertexCount) continue;
            if (owner[vertex] == UINT32_MAX) owner[vertex] = root;
            else if (owner[vertex] != root) shared[vertex] = 1;
        }
    }
    bool hasShared = false;
    for (uint8_t value : shared) if (value) hasShared = true;
    if (!hasShared) return;

    std::map<std::pair<uint32_t, uint32_t>, uint32_t> splitIds;
    for (uint32_t tri = 0; tri < faceCount; ++tri) {
        uint32_t root = dsu.find(tri);
        for (uint32_t corner = 0; corner < 3; ++corner) {
            uint32_t vertex = mesh.triangles[tri][corner];
            if (vertex >= vertexCount || !shared[vertex]) continue;
            std::pair<uint32_t, uint32_t> key{vertex, root};
            auto it = splitIds.find(key);
            uint32_t newId;
            if (it == splitIds.end()) {
                newId = uint32_t(mesh.vertices.size());
                mesh.vertices.push_back(mesh.vertices[vertex]);
                splitIds.emplace(key, newId);
            } else {
                newId = it->second;
            }
            mesh.triangles[tri][corner] = newId;
        }
    }
}

void buildVertexBvh(const Mesh& mesh, Workspace::Bvh& bvh) {
    bvh.clear();
    uint32_t count = uint32_t(mesh.vertices.size());
    if (count == 0) return;
    constexpr uint32_t leafBit = 0x80000000u;
    bvh.nodes.reserve(size_t(2) * count - 1);
    bvh.order.resize(count);
    for (uint32_t i = 0; i < count; ++i) bvh.order[i] = i;
    auto build = [&](auto&& self, uint32_t lo, uint32_t hi) -> uint32_t {
        uint32_t nodeIndex = uint32_t(bvh.nodes.size());
        bvh.nodes.push_back(Workspace::BvhNode{});
        Vec3 mn{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(),
                std::numeric_limits<double>::infinity()};
        Vec3 mx{-std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
                -std::numeric_limits<double>::infinity()};
        for (uint32_t k = lo; k < hi; ++k) {
            const Vec3& p = mesh.vertices[bvh.order[k]];
            mn.x = min(mn.x, p.x); mn.y = min(mn.y, p.y); mn.z = min(mn.z, p.z);
            mx.x = max(mx.x, p.x); mx.y = max(mx.y, p.y); mx.z = max(mx.z, p.z);
        }
        bvh.nodes[nodeIndex].mn = mn;
        bvh.nodes[nodeIndex].mx = mx;
        if (hi - lo == 1) {
            bvh.nodes[nodeIndex].child0 = leafBit | bvh.order[lo];
            bvh.nodes[nodeIndex].child1 = 0;
            return nodeIndex;
        }
        uint32_t axis = 0;
        double rx = mx.x - mn.x, ry = mx.y - mn.y, rz = mx.z - mn.z;
        if (ry > rx && ry >= rz) axis = 1;
        else if (rz > rx && rz > ry) axis = 2;
        uint32_t mid = lo + (hi - lo) / 2;
        std::nth_element(bvh.order.begin() + lo, bvh.order.begin() + mid,
                         bvh.order.begin() + hi, [&](uint32_t lhs, uint32_t rhs) {
                             const Vec3& a = mesh.vertices[lhs];
                             const Vec3& b = mesh.vertices[rhs];
                             double ca = axis == 0 ? a.x : axis == 1 ? a.y : a.z;
                             double cb = axis == 0 ? b.x : axis == 1 ? b.y : b.z;
                             if (ca != cb) return ca < cb;
                             return lhs < rhs;
                         });
        uint32_t left = self(self, lo, mid);
        uint32_t right = self(self, mid, hi);
        bvh.nodes[nodeIndex].child0 = left;
        bvh.nodes[nodeIndex].child1 = right;
        return nodeIndex;
    };
    build(build, 0, count);
}

void pointsOnSegment(const Mesh& mesh, const Workspace::Bvh& bvh, const Vec3& a, const Vec3& b,
                     double distanceEps, Workspace& ws, std::vector<uint32_t>& result) {
    result.clear();
    double dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
    double lengthSquared = dx * dx + dy * dy + dz * dz;
    if (!(lengthSquared > 0)) return;
    Vec3 boxMin{std::min(a.x, b.x) - distanceEps, std::min(a.y, b.y) - distanceEps,
                std::min(a.z, b.z) - distanceEps};
    Vec3 boxMax{std::max(a.x, b.x) + distanceEps, std::max(a.y, b.y) + distanceEps,
                std::max(a.z, b.z) + distanceEps};
    ws.queryStack.clear();
    ws.queryStack.push_back(0);
    double distanceSquaredEps = distanceEps * distanceEps;
    while (!ws.queryStack.empty()) {
        uint32_t nodeIndex = ws.queryStack.back();
        ws.queryStack.pop_back();
        if (nodeIndex >= bvh.nodes.size()) continue;
        const Workspace::BvhNode& node = bvh.nodes[nodeIndex];
        if (!aabbOverlap(boxMin, boxMax, node.mn, node.mx)) continue;
        if ((node.child0 & 0x80000000u) != 0) {
            uint32_t vertex = node.child0 & 0x7fffffffu;
            const Vec3& p = mesh.vertices[vertex];
            double px = p.x - a.x, py = p.y - a.y, pz = p.z - a.z;
            double t = (px * dx + py * dy + pz * dz) / lengthSquared;
            if (t < -1.0e-12 || t > 1.000000000001) continue;
            double clamped = std::max(0.0, std::min(1.0, t));
            double qx = a.x + dx * clamped - p.x;
            double qy = a.y + dy * clamped - p.y;
            double qz = a.z + dz * clamped - p.z;
            if (qx * qx + qy * qy + qz * qz <= distanceSquaredEps) result.push_back(vertex);
        } else {
            if (node.child0 < bvh.nodes.size()) ws.queryStack.push_back(node.child0);
            if (node.child1 < bvh.nodes.size()) ws.queryStack.push_back(node.child1);
        }
    }
    std::sort(result.begin(), result.end(), [&](uint32_t lhs, uint32_t rhs) {
        const Vec3& p = mesh.vertices[lhs];
        const Vec3& q = mesh.vertices[rhs];
        double tl = ((p.x - a.x) * dx + (p.y - a.y) * dy + (p.z - a.z) * dz) / lengthSquared;
        double tr = ((q.x - a.x) * dx + (q.y - a.y) * dy + (q.z - a.z) * dz) / lengthSquared;
        if (tl != tr) return tl < tr;
        return lhs < rhs;
    });
    result.erase(std::unique(result.begin(), result.end()), result.end());
}

Status refineTJunctions(Mesh& mesh, Workspace& ws) {
    uint32_t faceCount = uint32_t(mesh.triangles.size());
    if (faceCount == 0 || mesh.vertices.empty()) return Status::Ok;
    buildVertexBvh(mesh, ws.bvhA);
    double scale = 1.0;
    for (const Vec3& v : mesh.vertices)
        scale = std::max(scale, std::max(std::abs(v.x), std::max(std::abs(v.y), std::abs(v.z))));
    double tolerance = 1.0e-11 * scale;
    ws.mergeTriangles.clear();
    ws.mergeTriangles.reserve(size_t(faceCount) * 2);
    std::vector<uint32_t> edgePoints;
    auto appendBoundaryTriangles = [&](const std::vector<uint32_t>& boundary) {
        std::vector<uint32_t> remaining(boundary.size());
        for (uint32_t i = 0; i < boundary.size(); ++i) remaining[i] = i;
        while (remaining.size() > 3) {
            bool foundEar = false;
            for (size_t pos = 0; pos < remaining.size(); ++pos) {
                uint32_t previous = remaining[(pos + remaining.size() - 1) % remaining.size()];
                uint32_t current = remaining[pos];
                uint32_t next = remaining[(pos + 1) % remaining.size()];
                const Vec3& a = mesh.vertices[boundary[previous]];
                const Vec3& b = mesh.vertices[boundary[current]];
                const Vec3& c = mesh.vertices[boundary[next]];
                double ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z;
                double vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
                double cx = uy * vz - uz * vy;
                double cy = uz * vx - ux * vz;
                double cz = ux * vy - uy * vx;
                double areaSquared = cx * cx + cy * cy + cz * cz;
                if (!(areaSquared > 1.0e-28)) continue;
                ws.mergeTriangles.push_back({boundary[previous], boundary[current], boundary[next]});
                remaining.erase(remaining.begin() + ptrdiff_t(pos));
                foundEar = true;
                break;
            }
            if (!foundEar) return;
        }
        if (remaining.size() == 3) {
            ws.mergeTriangles.push_back({boundary[remaining[0]], boundary[remaining[1]],
                                         boundary[remaining[2]]});
        }
    };
    for (uint32_t face = 0; face < faceCount; ++face) {
        const auto& triangle = mesh.triangles[face];
        std::vector<uint32_t> boundary;
        boundary.reserve(16);
        boundary.push_back(triangle[0]);
        for (uint32_t edge = 0; edge < 3; ++edge) {
            uint32_t a = triangle[edge];
            uint32_t b = triangle[(edge + 1) % 3];
            pointsOnSegment(mesh, ws.bvhA, mesh.vertices[a], mesh.vertices[b], tolerance, ws, edgePoints);
            for (uint32_t point : edgePoints) {
                if (point != a && point != b) boundary.push_back(point);
            }
            if (edge < 2) boundary.push_back(b);
        }
        boundary.erase(std::unique(boundary.begin(), boundary.end()), boundary.end());
        appendBoundaryTriangles(boundary);
    }
    if (ws.mergeTriangles.empty()) return Status::InvalidResultTopology;
    mesh.triangles.swap(ws.mergeTriangles);
    return Status::Ok;
}

} // namespace

Status BooleanEngine::execute(const Mesh& meshA, const Mesh& meshB, BooleanOp operation,
                                Mesh& out, Metrics& metrics, Workspace* workspace) {
    if (meshA.vertices.size() > std::numeric_limits<uint32_t>::max() ||
        meshB.vertices.size() > std::numeric_limits<uint32_t>::max() ||
        meshA.triangles.size() > std::numeric_limits<uint32_t>::max() ||
        meshB.triangles.size() > std::numeric_limits<uint32_t>::max())
        return Status::InvalidArgument;
    for (const Vec3& v : meshA.vertices) if (!finiteVec3(v)) return Status::NonFiniteCoordinate;
    for (const Vec3& v : meshB.vertices) if (!finiteVec3(v)) return Status::NonFiniteCoordinate;

    Workspace& ws = workspace ? *workspace : ownedWorkspace_;
    ws.setConfig(config_);
    using StageClock = std::chrono::steady_clock;
    auto stageStart = StageClock::now();
    auto stageLast = stageStart;
    bool stageTrace = std::getenv("GSB_STAGE") != nullptr;
    auto stageTick = [&](const char* name) {
        auto now = StageClock::now();
        if (stageTrace) {
            double delta = std::chrono::duration<double, std::milli>(now - stageLast).count();
            double total = std::chrono::duration<double, std::milli>(now - stageStart).count();
            std::fprintf(stderr, "[gsb-stage] %-18s delta=%8.3f ms total=%9.3f\n", name, delta, total);
        }
        stageLast = now;
    };

    if (meshA.triangles.empty() || meshB.triangles.empty()) {
        const Mesh* source = nullptr;
        if (meshA.triangles.empty() && meshB.triangles.empty()) {
            out.vertices.clear();
            out.triangles.clear();
            metrics = Metrics{};
            metrics.closedManifold = true;
            return Status::Ok;
        }
        if (meshA.triangles.empty()) {
            source = (operation == BooleanOp::Difference || operation == BooleanOp::Intersection)
                         ? nullptr : &meshB;
        } else {
            source = (operation == BooleanOp::Intersection || operation == BooleanOp::Difference)
                         ? &meshA : &meshB;
        }
        if (source == nullptr) {
            out.vertices.clear();
            out.triangles.clear();
            metrics = Metrics{};
            metrics.closedManifold = true;
            return Status::Ok;
        }
        return copyMeshReuse(*source, out, metrics);
    }

    if (config_.validateInputs) {
        ValidationReport reportA, reportB;
        Status statusA = validateMesh(meshA, reportA, false, config_);
        if (statusA != Status::Ok) return statusA;
        Status statusB = validateMesh(meshB, reportB, false, config_);
        if (statusB != Status::Ok) return statusB;
    }
    stageTick("validate_inputs");

    ws.clearRun();
    uint32_t countA = uint32_t(meshA.triangles.size());
    uint32_t countB = uint32_t(meshB.triangles.size());
    uint32_t totalGids = countA + countB;
    if (ws.seedsByTriangle.size() != totalGids) ws.seedsByTriangle.resize(totalGids);
    if (ws.contactsByTriangle.size() != totalGids) ws.contactsByTriangle.resize(totalGids);
    for (auto& list : ws.seedsByTriangle) list.clear();
    for (auto& list : ws.contactsByTriangle) list.clear();
    ws.pairCandidates = ws.pairCoplanar = ws.pairSegments = ws.cutSeeds = 0;

    buildBvh(meshA, ws.bvhA);
    buildBvh(meshB, ws.bvhB);
    stageTick("build_bvh");
    const LD pairScale = max(coordinateScale(meshA), coordinateScale(meshB));

    uint32_t pairId = 0;
    for (uint32_t triangleA = 0; triangleA < countA; ++triangleA) {
        const auto& triA = meshA.triangles[triangleA];
        Vec3 amin{std::numeric_limits<double>::infinity(),
                   std::numeric_limits<double>::infinity(),
                   std::numeric_limits<double>::infinity()};
        Vec3 amax{-std::numeric_limits<double>::infinity(),
                  -std::numeric_limits<double>::infinity(),
                  -std::numeric_limits<double>::infinity()};
        for (uint32_t corner = 0; corner < 3; ++corner) {
            const Vec3& v = meshA.vertices[triA[corner]];
            amin.x = min(amin.x, v.x); amin.y = min(amin.y, v.y); amin.z = min(amin.z, v.z);
            amax.x = max(amax.x, v.x); amax.y = max(amax.y, v.y); amax.z = max(amax.z, v.z);
        }
        ws.queryStack.clear();
        ws.queryStack.push_back(0);
        while (!ws.queryStack.empty()) {
            uint32_t nodeIndex = ws.queryStack.back();
            ws.queryStack.pop_back();
            if (nodeIndex >= ws.bvhB.nodes.size()) continue;
            const Workspace::BvhNode& node = ws.bvhB.nodes[nodeIndex];
            if (!aabbOverlap(amin, amax, node.mn, node.mx)) continue;
            if ((node.child0 & 0x80000000u) != 0) {
                uint32_t triangleB = node.child0 & 0x7fffffffu;
                ++ws.pairCandidates;
                impl::processTrianglePair(meshA, meshB, triangleA, triangleB, countA,
                                          ws, pairId++, pairScale, config_);
            } else {
                if (node.child0 < ws.bvhB.nodes.size()) ws.queryStack.push_back(node.child0);
                if (node.child1 < ws.bvhB.nodes.size()) ws.queryStack.push_back(node.child1);
            }
        }
    }
    stageTick("pair_scan");
    if (stageTrace) std::fprintf(stderr, "[gsb-stage] counters candidates=%llu coplanar=%llu segments=%llu seeds=%zu contacts=%zu candidatesOut=%zu\n",
                                 (unsigned long long)ws.pairCandidates,
                                 (unsigned long long)ws.pairCoplanar,
                                 (unsigned long long)ws.pairSegments,
                                 ws.lineSeeds.size(), ws.contacts.size(), ws.candidates.size());

    Status status = impl::buildCandidates(meshA, meshB, ws, config_);
    if (status != Status::Ok) return status;
    stageTick("arrange_candidates");
    status = impl::weldPointPool(ws, config_.weldDistance);
    if (status != Status::Ok) return status;
    for (Workspace::Candidate& candidate : ws.candidates)
        for (uint32_t& vertex : candidate.vertex)
            vertex = ws.pointRemap[vertex];
    status = impl::classifyCandidates(meshA, meshB, ws, config_);
    if (status != Status::Ok) return status;
    stageTick("classify");

    out.vertices.clear();
    out.triangles.clear();
    out.vertices.reserve(ws.pointPool.size());
    out.triangles.reserve(ws.candidates.size());
    ws.dsuParent.assign(ws.pointPool.size(), UINT32_MAX);
    auto compactVertex = [&](uint32_t root) -> uint32_t {
        uint32_t& compactId = ws.dsuParent[root];
        if (compactId == UINT32_MAX) {
            compactId = uint32_t(out.vertices.size());
            out.vertices.push_back(ws.pointPool[root]);
        }
        return compactId;
    };

    for (const Workspace::Candidate& candidate : ws.candidates) {
        bool sideA = candidate.sourceGid < countA;
        bool keep = false;
        bool flip = false;
        impl::selectCandidate(candidate, operation, sideA, keep, flip);
        if (!keep) continue;
        uint32_t v0 = compactVertex(candidate.vertex[0]);
        uint32_t v1 = compactVertex(candidate.vertex[1]);
        uint32_t v2 = compactVertex(candidate.vertex[2]);
        if (v0 == v1 || v1 == v2 || v0 == v2) continue;
        std::array<uint32_t, 3> face{v0, v1, v2};
        if (flip) std::swap(face[1], face[2]);
        out.triangles.push_back(face);
    }
    stageTick("emit");

    if (out.triangles.empty()) {
        out.vertices.clear();
        metrics = Metrics{};
        metrics.vertexCount = 0;
        metrics.triangleCount = 0;
        metrics.closedManifold = true;
        return Status::Ok;
    }

    if (config_.refineTJunction) {
        Status refineStatus = refineTJunctions(out, ws);
        if (refineStatus != Status::Ok) return refineStatus;
    }
    stageTick("refine_tjunctions");

    if (config_.mergeCoplanar) {
        Status mergeStatus = impl::mergeCoplanarPatches(ws, out);
        if (mergeStatus != Status::Ok) return mergeStatus;
    }
    stageTick("merge_coplanar");

    if (config_.splitSharedVertices) splitSharedComponentVertices(out);
    Metrics preliminary = computeMetrics(out);
    if (preliminary.volume < 0.0) {
        for (auto& triangle : out.triangles) std::swap(triangle[1], triangle[2]);
    }
    metrics = computeMetrics(out);

    ValidationReport report;
    Status validationStatus = validateMesh(out, report, false, config_);
    metrics.vertexCount = uint32_t(out.vertices.size());
    metrics.triangleCount = uint32_t(out.triangles.size());
    metrics.componentCount = report.components;
    metrics.closedManifold = report.closed && report.manifoldEdges &&
                             report.consistentOrientation && report.manifoldVertices &&
                             report.componentEuler;
    if (config_.verifyOutput && validationStatus != Status::Ok) return validationStatus;
    stageTick("validate_output");
    return Status::Ok;
}

Status booleanOperation(const Mesh& meshA, const Mesh& meshB, BooleanOp operation,
                        Mesh& out, Metrics& metrics, const EngineConfig& config) {
    BooleanEngine engine(config);
    return engine.execute(meshA, meshB, operation, out, metrics, &engine.ownedWorkspace());
}

Status validateMesh(const Mesh& mesh, ValidationReport& report,
                    bool checkSelfIntersection, const EngineConfig& config) {
    (void)checkSelfIntersection;
    (void)config;
    report = ValidationReport{};
    if (mesh.vertices.empty() && mesh.triangles.empty()) {
        report.finite = true;
        report.closed = true;
        report.manifoldEdges = true;
        report.consistentOrientation = true;
        report.manifoldVertices = true;
        report.componentEuler = true;
        return Status::Ok;
    }
    if (mesh.vertices.empty() || mesh.triangles.empty()) {
        report.message = "mesh must contain both vertices and triangles";
        return Status::InvalidArgument;
    }
    for (const Vec3& vertex : mesh.vertices) {
        if (!finiteVec3(vertex)) {
            report.finite = false;
            report.message = "non-finite coordinate";
            return Status::NonFiniteCoordinate;
        }
    }
    uint32_t vertexCount = uint32_t(mesh.vertices.size());
    uint32_t faceCount = uint32_t(mesh.triangles.size());
    for (const auto& triangle : mesh.triangles) {
        for (uint32_t index : triangle) if (index >= vertexCount) {
            report.message = "triangle index out of range";
            return Status::InvalidArgument;
        }
        R3 a = fromDouble(mesh.vertices[triangle[0]]);
        R3 b = fromDouble(mesh.vertices[triangle[1]]);
        R3 c = fromDouble(mesh.vertices[triangle[2]]);
        if (!(length3(cross3(b - a, c - a)) > 0)) {
            report.message = "degenerate triangle";
            return Status::DegenerateTriangle;
        }
    }

    struct EdgeRecord {
        uint64_t key;
        uint32_t triangle;
        uint32_t directedA;
        uint32_t directedB;
    };
    std::vector<EdgeRecord> edges;
    edges.reserve(size_t(faceCount) * 3);
    for (uint32_t tri = 0; tri < faceCount; ++tri) {
        const auto& triangle = mesh.triangles[tri];
        for (uint32_t local = 0; local < 3; ++local) {
            uint32_t a = triangle[local];
            uint32_t b = triangle[(local + 1) % 3];
            edges.push_back({edgeKey(a, b), tri, a, b});
        }
    }
    std::sort(edges.begin(), edges.end(), [](const EdgeRecord& a, const EdgeRecord& b) {
        return a.key < b.key;
    });

    Dsu dsu(faceCount);
    uint32_t boundaryGroups = 0;
    uint32_t nonManifoldGroups = 0;
    uint32_t inconsistentGroups = 0;
    for (size_t begin = 0; begin < edges.size();) {
        size_t end = begin + 1;
        while (end < edges.size() && edges[end].key == edges[begin].key) ++end;
        size_t count = end - begin;
        if (count == 1) {
            ++boundaryGroups;
        } else if (count == 2) {
            const EdgeRecord& first = edges[begin];
            const EdgeRecord& second = edges[begin + 1];
            dsu.unite(first.triangle, second.triangle);
            if (first.directedA == second.directedA && first.directedB == second.directedB)
                ++inconsistentGroups;
        } else {
            ++nonManifoldGroups;
        }
        begin = end;
    }

    std::vector<uint32_t> faceCountByRoot(faceCount, 0);
    std::vector<uint32_t> edgeCountByRoot(faceCount, 0);
    std::vector<uint32_t> vertexCountByRoot(faceCount, 0);
    std::vector<uint32_t> vertexMark(vertexCount, 0);
    std::vector<uint32_t> vertexOwner(vertexCount, UINT32_MAX);
    bool vertexComponentConsistent = true;
    for (uint32_t tri = 0; tri < faceCount; ++tri) ++faceCountByRoot[dsu.find(tri)];
    for (size_t begin = 0; begin < edges.size();) {
        size_t end = begin + 1;
        while (end < edges.size() && edges[end].key == edges[begin].key) ++end;
        uint32_t root = dsu.find(edges[begin].triangle);
        ++edgeCountByRoot[root];
        begin = end;
    }
    for (uint32_t tri = 0; tri < faceCount; ++tri) {
        uint32_t root = dsu.find(tri);
        for (uint32_t corner = 0; corner < 3; ++corner) {
            uint32_t vertex = mesh.triangles[tri][corner];
            if (vertexMark[vertex] != root + 1) {
                vertexMark[vertex] = root + 1;
                ++vertexCountByRoot[root];
            }
            if (vertexOwner[vertex] == UINT32_MAX) vertexOwner[vertex] = root;
            else if (vertexOwner[vertex] != root) vertexComponentConsistent = false;
        }
    }

    uint32_t components = 0;
    bool eulerConsistent = true;
    for (uint32_t root = 0; root < faceCount; ++root) {
        if (faceCountByRoot[root] == 0) continue;
        ++components;
        int64_t euler = int64_t(vertexCountByRoot[root]) -
                         int64_t(edgeCountByRoot[root]) +
                         int64_t(faceCountByRoot[root]);
        if (euler % 2 != 0 || euler > 2) eulerConsistent = false;
    }

    report.boundaryEdges = boundaryGroups;
    report.nonManifoldEdges = nonManifoldGroups;
    report.components = components;
    report.closed = boundaryGroups == 0;
    report.manifoldEdges = nonManifoldGroups == 0;
    report.consistentOrientation = inconsistentGroups == 0;
    report.manifoldVertices = vertexComponentConsistent;
    report.componentEuler = eulerConsistent;
    report.noSelfIntersection = !checkSelfIntersection;

    if (boundaryGroups != 0) {
        report.message = "boundary edge";
        return Status::EdgeNotClosed;
    }
    if (nonManifoldGroups != 0) {
        report.message = "non-manifold edge";
        return Status::NonManifoldEdge;
    }
    if (inconsistentGroups != 0) {
        report.message = "inconsistent orientation";
        return Status::InconsistentOrientation;
    }
    if (!vertexComponentConsistent) {
        report.message = "separate components share a vertex";
        return Status::DisconnectedVertexContact;
    }
    if (!eulerConsistent) {
        report.message = "component Euler characteristic is not orientable";
        return Status::NonManifoldVertex;
    }
    return Status::Ok;
}

struct GsbBooleanHandle {
    EngineConfig config;
    BooleanEngine engine;
    explicit GsbBooleanHandle(const EngineConfig* supplied) {
        if (supplied) config = *supplied;
        engine.setConfig(config);
    }
};

GsbBooleanHandle* gsb_create(const EngineConfig* config) {
    return new GsbBooleanHandle(config);
}

void gsb_destroy(GsbBooleanHandle* handle) { delete handle; }

void gsb_result_release(GsbResult* result) {
    if (!result) return;
    delete[] result->vertices;
    delete[] result->triangles;
    *result = GsbResult{};
}

int gsb_execute(GsbBooleanHandle* handle, const GsbMeshView* viewA, const GsbMeshView* viewB,
                int operation, GsbResult* result) {
    if (!handle || !viewA || !viewB || !result || !viewA->vertices || !viewB->vertices ||
        !viewA->triangles || !viewB->triangles)
        return int(Status::InvalidArgument);
    gsb_result_release(result);
    if (operation < 0 || operation > 2) return int(Status::InvalidArgument);

    Mesh meshA, meshB;
    meshA.vertices.resize(viewA->vertexCount);
    meshB.vertices.resize(viewB->vertexCount);
    for (uint32_t i = 0; i < viewA->vertexCount; ++i)
        meshA.vertices[i] = {viewA->vertices[3 * i], viewA->vertices[3 * i + 1], viewA->vertices[3 * i + 2]};
    for (uint32_t i = 0; i < viewB->vertexCount; ++i)
        meshB.vertices[i] = {viewB->vertices[3 * i], viewB->vertices[3 * i + 1], viewB->vertices[3 * i + 2]};
    meshA.triangles.resize(viewA->triangleCount);
    meshB.triangles.resize(viewB->triangleCount);
    for (uint32_t i = 0; i < viewA->triangleCount; ++i)
        meshA.triangles[i] = {viewA->triangles[3 * i], viewA->triangles[3 * i + 1], viewA->triangles[3 * i + 2]};
    for (uint32_t i = 0; i < viewB->triangleCount; ++i)
        meshB.triangles[i] = {viewB->triangles[3 * i], viewB->triangles[3 * i + 1], viewB->triangles[3 * i + 2]};

    Mesh output;
    Metrics metrics;
    Status status = handle->engine.executeIntoOwnedWorkspace(
        meshA, meshB, static_cast<BooleanOp>(operation), output, metrics);
    result->status = int(status);
    if (status != Status::Ok) return int(status);

    result->vertexCount = uint32_t(output.vertices.size());
    result->triangleCount = uint32_t(output.triangles.size());
    result->vertexCapacity = result->vertexCount;
    result->triangleCapacity = result->triangleCount;
    result->volume = metrics.volume;
    result->area = metrics.area;
    if (result->vertexCount) {
        result->vertices = new double[size_t(result->vertexCount) * 3];
        for (uint32_t i = 0; i < result->vertexCount; ++i) {
            result->vertices[3 * i] = output.vertices[i].x;
            result->vertices[3 * i + 1] = output.vertices[i].y;
            result->vertices[3 * i + 2] = output.vertices[i].z;
        }
    }
    if (result->triangleCount) {
        result->triangles = new uint32_t[size_t(result->triangleCount) * 3];
        for (uint32_t i = 0; i < result->triangleCount; ++i) {
            result->triangles[3 * i] = output.triangles[i][0];
            result->triangles[3 * i + 1] = output.triangles[i][1];
            result->triangles[3 * i + 2] = output.triangles[i][2];
        }
    }
    return 0;
}

} // namespace gsb

namespace gsb {
namespace impl {

using LD = long double;
constexpr uint32_t BVH_LEAF_BIT = 0x80000000u;
constexpr uint32_t BVH_LEAF_MASK = 0x7fffffffu;

bool rayHitsAabb(const Vec3& origin, const Workspace::BvhNode& node, const LD direction[3]) {
    LD o[3] = {(LD)origin.x, (LD)origin.y, (LD)origin.z};
    LD mn[3] = {(LD)node.mn.x, (LD)node.mn.y, (LD)node.mn.z};
    LD mx[3] = {(LD)node.mx.x, (LD)node.mx.y, (LD)node.mx.z};
    LD low = -std::numeric_limits<LD>::infinity();
    LD high = std::numeric_limits<LD>::infinity();
    for (int axis = 0; axis < 3; ++axis) {
        if (fabsl(direction[axis]) < 1.0e-24L) {
            if (o[axis] < mn[axis] || o[axis] > mx[axis]) return false;
        } else {
            LD t1 = (mn[axis] - o[axis]) / direction[axis];
            LD t2 = (mx[axis] - o[axis]) / direction[axis];
            if (t1 > t2) std::swap(t1, t2);
            low = max(low, t1);
            high = min(high, t2);
            if (low > high) return false;
        }
    }
    return high >= max(low, 0.0L);
}

int windingRay(const Vec3& origin, const Mesh& mesh, const Workspace::Bvh& bvh,
               const LD direction[3], Workspace& ws, bool& clean) {
    clean = true;
    LD winding = 0;
    ws.queryStack.clear();
    ws.queryStack.push_back(0);
    while (!ws.queryStack.empty()) {
        uint32_t nodeIndex = ws.queryStack.back();
        ws.queryStack.pop_back();
        if (nodeIndex >= bvh.nodes.size()) continue;
        const Workspace::BvhNode& node = bvh.nodes[nodeIndex];
        if (!rayHitsAabb(origin, node, direction)) continue;
        if ((node.child0 & BVH_LEAF_BIT) != 0) {
            uint32_t triangleIndex = node.child0 & BVH_LEAF_MASK;
            if (triangleIndex >= mesh.triangles.size()) continue;
            const auto& triangle = mesh.triangles[triangleIndex];
            R3 o = fromDouble(origin);
            R3 d{direction[0], direction[1], direction[2]};
            R3 a = fromDouble(mesh.vertices[triangle[0]]);
            R3 b = fromDouble(mesh.vertices[triangle[1]]);
            R3 c = fromDouble(mesh.vertices[triangle[2]]);
            R3 e1 = b - a;
            R3 e2 = c - a;
            R3 h = cross3(d, e2);
            LD denominator = dot3(e1, h);
            if (fabsl(denominator) < 1.0e-24L) continue;
            LD inverse = 1.0L / denominator;
            R3 relative = o - a;
            LD u = inverse * dot3(relative, h);
            R3 q = cross3(relative, e1);
            LD v = inverse * dot3(d, q);
            LD t = inverse * dot3(e2, q);
            LD w = 1.0L - u - v;
            if (u < -1.0e-13L || v < -1.0e-13L || w < -1.0e-13L ||
                u > 1.000000000001L || v > 1.000000000001L || w > 1.000000000001L)
                continue;
            if (t <= 1.0e-20L) continue;
            if (u <= 1.0e-12L || v <= 1.0e-12L || w <= 1.0e-12L) clean = false;
            R3 normal = cross3(e1, e2);
            LD signValue = dot3(normal, d);
            if (signValue > 0) winding += 1.0L;
            else if (signValue < 0) winding -= 1.0L;
        } else {
            if (node.child0 < bvh.nodes.size()) ws.queryStack.push_back(node.child0);
            if (node.child1 < bvh.nodes.size()) ws.queryStack.push_back(node.child1);
        }
    }
    return int(llroundl(winding));
}

int classifyPoint(const Vec3& point, const Mesh& mesh, const Workspace::Bvh& bvh,
                  Workspace& ws, LD scale) {
    (void)scale;
    std::array<std::array<LD, 3>, 3> directions{{
        {{1.0L, 0.371L, 0.713L}},
        {{0.213L, 1.0L, 0.417L}},
        {{0.537L, 0.291L, 1.0L}}
    }};
    for (auto& direction : directions) {
        LD length = sqrtl(direction[0] * direction[0] + direction[1] * direction[1] +
                           direction[2] * direction[2]);
        for (LD& component : direction) component /= length;
    }
    int votes[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        bool clean = false;
        votes[i] = windingRay(point, mesh, bvh, directions[i].data(), ws, clean);
        if (clean) return votes[i];
    }
    std::sort(votes, votes + 3);
    return votes[1];
}

bool candidateInContact(const Workspace::Candidate& candidate,
                       const Workspace::ContactRec& contact, Workspace& ws,
                       const Mesh& meshA, const Mesh& meshB, uint32_t countA, LD scale) {
    R3 p = fromDouble(candidate.representative);
    bool sourceIsA = candidate.sourceGid == contact.triangleA;
    const Mesh& sourceMesh = sourceIsA ? meshA : meshB;
    uint32_t localTriangle = sourceIsA ? candidate.sourceGid : candidate.sourceGid - countA;
    const auto& sourceTriangle = sourceMesh.triangles[localTriangle];
    R3 sourceA = fromDouble(sourceMesh.vertices[sourceTriangle[0]]);
    R3 sourceB = fromDouble(sourceMesh.vertices[sourceTriangle[1]]);
    R3 sourceC = fromDouble(sourceMesh.vertices[sourceTriangle[2]]);
    R3 normal = normalized3(cross3(sourceB - sourceA, sourceC - sourceA));
    R3 origin = fromDouble(ws.pointPool[contact.polygonIds[0]]);
    LD planeEps = 1.0e-10L * max(1.0L, scale);
    if (fabsl(dot3(normal, p - origin)) > planeEps) return false;
    LD edgeEps = 1.0e-10L * scale * scale;
    int signs = 0;
    uint8_t count = contact.polygonCount;
    for (uint8_t i = 0; i < count; ++i) {
        R3 q = fromDouble(ws.pointPool[contact.polygonIds[i]]);
        R3 next = fromDouble(ws.pointPool[contact.polygonIds[(i + 1) % count]]);
        LD side = dot3(normal, cross3(next - q, p - q));
        if (side > edgeEps) signs |= 1;
        if (side < -edgeEps) signs |= 2;
        if (signs == 3) return false;
    }
    return true;
}

Status classifyCandidates(const Mesh& meshA, const Mesh& meshB, Workspace& ws,
                           const EngineConfig& config) {
    uint32_t countA = uint32_t(meshA.triangles.size());
    LD scale = max(coordinateScale(meshA), coordinateScale(meshB));
    (void)config;
    for (Workspace::Candidate& candidate : ws.candidates) {
        uint32_t gid = candidate.sourceGid;
        bool sideA = gid < countA;
        bool contactFound = false;
        const auto& contactIds = ws.contactsByTriangle[gid];
        for (uint32_t contactId : contactIds) {
            const Workspace::ContactRec& contact = ws.contacts[contactId];
            if (candidateInContact(candidate, contact, ws, meshA, meshB, countA, scale)) {
                candidate.classification = contact.orientationSign >= 0 ? 2 : 3;
                candidate.contactSign = contact.orientationSign;
                candidate.contactOther = contact.triangleA == gid ? contact.triangleB : contact.triangleA;
                contactFound = true;
                break;
            }
        }
        if (contactFound) continue;
        const Mesh& opposite = sideA ? meshB : meshA;
        const Workspace::Bvh& bvh = sideA ? ws.bvhB : ws.bvhA;
        int winding = classifyPoint(candidate.representative, opposite, bvh, ws, scale);
        candidate.classification = winding != 0 ? 1 : 0;
    }
    return Status::Ok;
}

struct Decision {
    bool keep = false;
    bool flip = false;
};

Decision decideCandidate(const Workspace::Candidate& candidate, BooleanOp operation, bool sideA) {
    if (candidate.classification == 2) {
        if (operation == BooleanOp::Union || operation == BooleanOp::Intersection)
            return {sideA, false};
        return {false, false};
    }
    if (candidate.classification == 3) {
        if (operation == BooleanOp::Difference) return {sideA, false};
        return {false, false};
    }
    bool inside = candidate.classification == 1;
    if (sideA) {
        if (operation == BooleanOp::Intersection) return {inside, false};
        return {!inside, false};
    }
    if (operation == BooleanOp::Intersection) return {inside, false};
    if (operation == BooleanOp::Union) return {!inside, false};
    return {inside, true};
}

void selectCandidate(const Workspace::Candidate& candidate, BooleanOp operation,
                     bool sideA, bool& keep, bool& flip) {
    Decision decision = decideCandidate(candidate, operation, sideA);
    keep = decision.keep;
    flip = decision.flip;
}

struct EarPoint {
    uint32_t id;
    P2 p;
};

std::vector<EarPoint> cleanEarPoints(std::vector<EarPoint> points) {
    const LD duplicateDistance = 1.0e-15L;
    std::vector<EarPoint> result;
    result.reserve(points.size());
    for (const EarPoint& point : points) {
        if (result.empty() || distance2(result.back().p, point.p) > duplicateDistance)
            result.push_back(point);
    }
    while (result.size() > 3 && distance2(result.front().p, result.back().p) <= duplicateDistance)
        result.pop_back();
    return result;
}

bool pointInTriangle2(const P2& p, const P2& a, const P2& b, const P2& c, LD eps) {
    LD s1 = cross2(b - a, p - a);
    LD s2 = cross2(c - b, p - b);
    LD s3 = cross2(a - c, p - c);
    return (s1 >= -eps && s2 >= -eps && s3 >= -eps) ||
           (s1 <= eps && s2 <= eps && s3 <= eps);
}

Status earTriangulate(const std::vector<EarPoint>& input, const R3& desiredNormal,
                      const Mesh& output, std::vector<std::array<uint32_t, 3>>& triangles) {
    if (input.size() < 3) return Status::Ok;
    std::vector<EarPoint> polygon = input;
    if (signedArea2([&] { std::vector<P2> p; for (const auto& q : polygon) p.push_back(q.p); return p; }()) < 0)
        std::reverse(polygon.begin(), polygon.end());
    std::vector<uint32_t> remaining(polygon.size());
    for (uint32_t i = 0; i < polygon.size(); ++i) remaining[i] = i;
    LD scale = 1.0L;
    for (const EarPoint& q : polygon) scale = max(scale, max(fabsl(q.p.x), fabsl(q.p.y)));
    LD areaEps = 1.0e-22L * scale * scale;
    LD insideEps = 1.0e-14L * scale * scale;
    bool convexPolygon = true;
    LD convexTurnEps = 1.0e-14L * scale * scale;
    for (size_t i = 0; i < polygon.size(); ++i) {
        const P2& previousPoint = polygon[(i + polygon.size() - 1) % polygon.size()].p;
        const P2& currentPoint = polygon[i].p;
        const P2& nextPoint = polygon[(i + 1) % polygon.size()].p;
        if (cross2(currentPoint - previousPoint, nextPoint - currentPoint) < -convexTurnEps) {
            convexPolygon = false;
            break;
        }
    }
    while (remaining.size() > 3) {
        bool foundEar = false;
        for (size_t pos = 0; pos < remaining.size(); ++pos) {
            uint32_t previousIndex = remaining[(pos + remaining.size() - 1) % remaining.size()];
            uint32_t currentIndex = remaining[pos];
            uint32_t nextIndex = remaining[(pos + 1) % remaining.size()];
            const EarPoint& previous = polygon[previousIndex];
            const EarPoint& current = polygon[currentIndex];
            const EarPoint& next = polygon[nextIndex];
            P2 incoming = current.p - previous.p;
            P2 outgoing = next.p - current.p;
            LD earArea = cross2(incoming, outgoing);
            LD incomingLength = length2(incoming);
            LD outgoingLength = length2(outgoing);
            LD collinearEarEps = 1.0e-12L * incomingLength * outgoingLength;
            if (earArea <= max(areaEps, collinearEarEps)) continue;
            bool containsVertex = false;
            if (!convexPolygon) {
                for (uint32_t index : remaining) {
                    if (index == previousIndex || index == currentIndex || index == nextIndex) continue;
                    if (pointInTriangle2(polygon[index].p, previous.p, current.p, next.p, insideEps)) {
                        containsVertex = true;
                        break;
                    }
                }
            }
            if (containsVertex) continue;
            std::array<uint32_t, 3> face{previous.id, current.id, next.id};
            R3 a = fromDouble(output.vertices[face[0]]);
            R3 b = fromDouble(output.vertices[face[1]]);
            R3 c = fromDouble(output.vertices[face[2]]);
            R3 normal = cross3(b - a, c - a);
            if (dot3(normal, desiredNormal) < 0) std::swap(face[1], face[2]);
            triangles.push_back(face);
            remaining.erase(remaining.begin() + ptrdiff_t(pos));
            foundEar = true;
            break;
        }
        if (!foundEar) {
            for (size_t pos = 0; pos < remaining.size(); ++pos) {
                uint32_t previousIndex = remaining[(pos + remaining.size() - 1) % remaining.size()];
                uint32_t currentIndex = remaining[pos];
                uint32_t nextIndex = remaining[(pos + 1) % remaining.size()];
                const EarPoint& previous = polygon[previousIndex];
                const EarPoint& current = polygon[currentIndex];
                const EarPoint& next = polygon[nextIndex];
                if (fabsl(cross2(current.p - previous.p, next.p - previous.p)) <= areaEps) {
                    remaining.erase(remaining.begin() + ptrdiff_t(pos));
                    foundEar = true;
                    break;
                }
            }
        }
        if (!foundEar) return Status::InvalidResultTopology;
    }
    std::array<uint32_t, 3> face{polygon[remaining[0]].id, polygon[remaining[1]].id, polygon[remaining[2]].id};
    R3 a = fromDouble(output.vertices[face[0]]);
    R3 b = fromDouble(output.vertices[face[1]]);
    R3 c = fromDouble(output.vertices[face[2]]);
    R3 finalNormal = cross3(b - a, c - a);
    if (face[0] == face[1] || face[1] == face[2] || face[0] == face[2] ||
        length3(finalNormal) <= areaEps)
        return Status::InvalidResultTopology;
    if (dot3(finalNormal, desiredNormal) < 0) std::swap(face[1], face[2]);
    triangles.push_back(face);
    return Status::Ok;
}

bool segmentsProperlyIntersect(const P2& a, const P2& b, const P2& c, const P2& d, LD eps) {
    auto orientation = [](const P2& p, const P2& q, const P2& r) { return cross2(q - p, r - p); };
    LD o1 = orientation(a, b, c), o2 = orientation(a, b, d);
    LD o3 = orientation(c, d, a), o4 = orientation(c, d, b);
    return ((o1 > eps && o2 < -eps) || (o1 < -eps && o2 > eps)) &&
           ((o3 > eps && o4 < -eps) || (o3 < -eps && o4 > eps));
}

bool pointInsideLoops(const P2& p, const std::vector<std::vector<EarPoint>>& loops) {
    bool insideOuter = false;
    for (const auto& loop : loops) {
        if (loop.size() < 3) continue;
        bool in = false;
        for (size_t i = 0, j = loop.size() - 1; i < loop.size(); j = i++) {
            const P2& a = loop[j].p;
            const P2& b = loop[i].p;
            if ((a.y > p.y) != (b.y > p.y)) {
                LD xIntersection = a.x + (p.y - a.y) * (b.x - a.x) / (b.y - a.y);
                if (xIntersection > p.x) in = !in;
            }
        }
        insideOuter = in;
        break;
    }
    if (!insideOuter) return false;
    for (size_t li = 1; li < loops.size(); ++li) {
        const auto& hole = loops[li];
        bool inHole = false;
        for (size_t i = 0, j = hole.size() - 1; i < hole.size(); j = i++) {
            const P2& a = hole[j].p;
            const P2& b = hole[i].p;
            if ((a.y > p.y) != (b.y > p.y)) {
                LD xIntersection = a.x + (p.y - a.y) * (b.x - a.x) / (b.y - a.y);
                if (xIntersection > p.x) inHole = !inHole;
            }
        }
        if (inHole) return false;
    }
    return true;
}

Status triangulateClusterLoops(const std::vector<std::vector<uint32_t>>& idLoops,
                               const Mesh& output, const R3& normal,
                               std::vector<std::array<uint32_t, 3>>& triangles) {
    if (idLoops.empty()) return Status::Ok;
    R3 u = normalized3(cross3(normal, R3{0, 0, 1}));
    if (length3(u) < 0.5L) u = normalized3(cross3(normal, R3{0, 1, 0}));
    R3 v = normalized3(cross3(normal, u));
    R3 origin = fromDouble(output.vertices[idLoops[0][0]]);
    auto mapPoint = [&](uint32_t id) {
        R3 p = fromDouble(output.vertices[id]) - origin;
        return P2{dot3(p, u), dot3(p, v)};
    };
    std::vector<std::vector<EarPoint>> loops;
    std::vector<LD> areas;
    for (const auto& ids : idLoops) {
        std::vector<EarPoint> loop;
        for (uint32_t id : ids) loop.push_back({id, mapPoint(id)});
        loop = cleanEarPoints(std::move(loop));
        if (loop.size() < 3) continue;
        loops.push_back(std::move(loop));
        std::vector<P2> points;
        for (const auto& p : loops.back()) points.push_back(p.p);
        areas.push_back(signedArea2(points));
    }
    if (loops.empty()) return Status::Ok;
    size_t outer = 0;
    for (size_t i = 1; i < loops.size(); ++i)
        if (fabsl(areas[i]) > fabsl(areas[outer])) outer = i;
    if (areas[outer] < 0) std::reverse(loops[outer].begin(), loops[outer].end());
    for (size_t i = 0; i < loops.size(); ++i)
        if (i != outer && areas[i] > 0) std::reverse(loops[i].begin(), loops[i].end());
    std::vector<EarPoint> combined = loops[outer];
    LD visibilityEps = 1.0e-14L;
    for (size_t holeIndex = 0; holeIndex < loops.size(); ++holeIndex) {
        if (holeIndex == outer) continue;
        const auto& hole = loops[holeIndex];
        size_t hIndex = 0;
        for (size_t i = 1; i < hole.size(); ++i)
            if (hole[i].p.x > hole[hIndex].p.x ||
                (hole[i].p.x == hole[hIndex].p.x && hole[i].p.y > hole[hIndex].p.y))
                hIndex = i;
        EarPoint bridgeStart = hole[hIndex];
        int bestTarget = -1;
        LD bestDistance = std::numeric_limits<LD>::infinity();
        for (size_t target = 0; target < combined.size(); ++target) {
            EarPoint bridgeEnd = combined[target];
            LD length = distance2(bridgeStart.p, bridgeEnd.p);
            if (length >= bestDistance) continue;
            bool crosses = false;
            auto checkSegment = [&](const EarPoint& a, const EarPoint& b) {
                for (const auto& loop : loops) {
                    for (size_t i = 0; i < loop.size(); ++i) {
                        const EarPoint& c = loop[i];
                        const EarPoint& d = loop[(i + 1) % loop.size()];
                        if (c.id == bridgeStart.id || d.id == bridgeStart.id ||
                            c.id == bridgeEnd.id || d.id == bridgeEnd.id) continue;
                        if (segmentsProperlyIntersect(bridgeStart.p, bridgeEnd.p, c.p, d.p, visibilityEps)) {
                            crosses = true;
                            return;
                        }
                    }
                    if (crosses) return;
                }
            };
            checkSegment(bridgeStart, bridgeEnd);
            if (crosses) continue;
            P2 mid = (bridgeStart.p + bridgeEnd.p) * 0.5L;
            std::vector<std::vector<EarPoint>> regionLoops = loops;
            if (!pointInsideLoops(mid, regionLoops)) continue;
            bestDistance = length;
            bestTarget = int(target);
        }
        if (bestTarget < 0) return Status::InvalidResultTopology;
        EarPoint bridgeEnd = combined[uint32_t(bestTarget)];
        size_t insertAt = size_t(bestTarget) + 1;
        std::vector<EarPoint> nextCombined;
        nextCombined.reserve(combined.size() + hole.size() + 2);
        for (size_t i = 0; i < insertAt && i < combined.size(); ++i) nextCombined.push_back(combined[i]);
        for (size_t k = 0; k <= hole.size(); ++k)
            nextCombined.push_back(hole[(hIndex + k) % hole.size()]);
        nextCombined.push_back(bridgeEnd);
        for (size_t i = insertAt; i < combined.size(); ++i) nextCombined.push_back(combined[i]);
        combined.swap(nextCombined);
    }
    return earTriangulate(combined, normal, output, triangles);
}

Status mergeCoplanarPatches(Workspace& ws, Mesh& output) {
    uint32_t faceCount = uint32_t(output.triangles.size());
    if (faceCount == 0) { output.vertices.clear(); return Status::Ok; }
    ws.outputEdges.clear();
    ws.outputEdges.reserve(size_t(faceCount) * 3);
    for (uint32_t tri = 0; tri < faceCount; ++tri) {
        for (uint32_t local = 0; local < 3; ++local) {
            uint32_t a = output.triangles[tri][local];
            uint32_t b = output.triangles[tri][(local + 1) % 3];
            ws.outputEdges.push_back({edgeKey(a, b), tri, local});
        }
    }
    std::sort(ws.outputEdges.begin(), ws.outputEdges.end(),
              [](const Workspace::OutputEdge& a, const Workspace::OutputEdge& b) { return a.key < b.key; });
    ws.edgeRedundant.assign(size_t(faceCount) * 3, 0);
    ws.mergeRoot.resize(faceCount);
    for (uint32_t i = 0; i < faceCount; ++i) ws.mergeRoot[i] = i;
    auto findRoot = [&](uint32_t x) {
        uint32_t root = x;
        while (ws.mergeRoot[root] != root) root = ws.mergeRoot[root];
        while (ws.mergeRoot[x] != x) {
            uint32_t next = ws.mergeRoot[x];
            ws.mergeRoot[x] = root;
            x = next;
        }
        return root;
    };
    auto uniteRoot = [&](uint32_t a, uint32_t b) {
        a = findRoot(a); b = findRoot(b);
        if (a != b) ws.mergeRoot[b] = a;
    };
    LD scale = 1.0L;
    for (const Vec3& v : output.vertices) scale = max(scale, max(fabsl((LD)v.x), max(fabsl((LD)v.y), fabsl((LD)v.z))));
    LD coplanarDistanceEps = 1.0e-11L * scale;
    for (size_t begin = 0; begin < ws.outputEdges.size();) {
        size_t end = begin + 1;
        while (end < ws.outputEdges.size() && ws.outputEdges[end].key == ws.outputEdges[begin].key) ++end;
        if (end - begin == 2) {
            const auto& e0 = ws.outputEdges[begin];
            const auto& e1 = ws.outputEdges[begin + 1];
            const auto& t0 = output.triangles[e0.tri];
            const auto& t1 = output.triangles[e1.tri];
            R3 a0 = fromDouble(output.vertices[t0[0]]);
            R3 b0 = fromDouble(output.vertices[t0[1]]);
            R3 c0 = fromDouble(output.vertices[t0[2]]);
            R3 a1 = fromDouble(output.vertices[t1[0]]);
            R3 b1 = fromDouble(output.vertices[t1[1]]);
            R3 c1 = fromDouble(output.vertices[t1[2]]);
            R3 n0 = normalized3(cross3(b0 - a0, c0 - a0));
            R3 n1 = normalized3(cross3(b1 - a1, c1 - a1));
            if (length3(n0) > 0 && length3(n1) > 0 && dot3(n0, n1) > 0.999999999999L) {
                uint32_t sharedA = output.triangles[e0.tri][e0.local];
                uint32_t sharedB = output.triangles[e0.tri][(e0.local + 1) % 3];
                uint32_t third1 = t1[0];
                for (uint32_t k = 0; k < 3; ++k)
                    if (t1[k] != sharedA && t1[k] != sharedB) third1 = t1[k];
                LD distance = fabsl(dot3(n0, fromDouble(output.vertices[third1]) - fromDouble(output.vertices[sharedA])));
                if (distance <= coplanarDistanceEps) {
                    ws.edgeRedundant[size_t(e0.tri) * 3 + e0.local] = 1;
                    ws.edgeRedundant[size_t(e1.tri) * 3 + e1.local] = 1;
                    uniteRoot(e0.tri, e1.tri);
                }
            }
        }
        begin = end;
    }
    struct BoundaryDir { uint64_t key; uint32_t to; };
    std::vector<BoundaryDir> boundaries;
    for (size_t begin = 0; begin < ws.outputEdges.size();) {
        size_t end = begin + 1;
        while (end < ws.outputEdges.size() && ws.outputEdges[end].key == ws.outputEdges[begin].key) ++end;
        if (end - begin == 2) {
            const auto& edge0 = ws.outputEdges[begin];
            const auto& edge1 = ws.outputEdges[begin + 1];
            uint32_t root0 = findRoot(edge0.tri);
            uint32_t root1 = findRoot(edge1.tri);
            if (root0 != root1) {
                uint32_t from0 = output.triangles[edge0.tri][edge0.local];
                uint32_t to0 = output.triangles[edge0.tri][(edge0.local + 1) % 3];
                boundaries.push_back({(uint64_t(root0) << 32) | uint64_t(from0), to0});
                uint32_t from1 = output.triangles[edge1.tri][edge1.local];
                uint32_t to1 = output.triangles[edge1.tri][(edge1.local + 1) % 3];
                boundaries.push_back({(uint64_t(root1) << 32) | uint64_t(from1), to1});
            }
        } else {
            for (size_t k = begin; k < end; ++k) {
                const auto& edge = ws.outputEdges[k];
                uint32_t root = findRoot(edge.tri);
                uint32_t from = output.triangles[edge.tri][edge.local];
                uint32_t to = output.triangles[edge.tri][(edge.local + 1) % 3];
                boundaries.push_back({(uint64_t(root) << 32) | uint64_t(from), to});
            }
        }
        begin = end;
    }
    std::sort(boundaries.begin(), boundaries.end(), [](const BoundaryDir& a, const BoundaryDir& b) {
        return a.key < b.key;
    });
    if (std::getenv("GSB_DEBUG_MERGE")) {
        std::fprintf(stderr, "merge faces=%u edges=%zu boundaries=%zu\n", faceCount, ws.outputEdges.size(), boundaries.size());
        for (size_t i = 0; i < boundaries.size() && i < 80; ++i)
            std::fprintf(stderr, "b[%zu] root=%u from=%u to=%u\n", i,
                         uint32_t(boundaries[i].key >> 32),
                         uint32_t(boundaries[i].key & 0xffffffffu), boundaries[i].to);
    }
    ws.boundaryVisit.assign(boundaries.size(), 0);
    std::map<uint32_t, std::vector<std::vector<uint32_t>>> loopsByRoot;
    for (size_t i = 0; i < boundaries.size(); ++i) {
        if (ws.boundaryVisit[i]) continue;
        uint32_t root = uint32_t(boundaries[i].key >> 32);
        uint32_t start = uint32_t(boundaries[i].key & 0xffffffffu);
        if (std::getenv("GSB_DEBUG_MERGE")) std::fprintf(stderr, "start loop i=%zu root=%u start=%u\n", i, root, start);
        std::vector<uint32_t> loop;
        uint32_t current = start;
        size_t currentIndex = i;
        for (uint32_t guard = 0; guard <= boundaries.size(); ++guard) {
            ws.boundaryVisit[currentIndex] = 1;
            loop.push_back(current);
            uint32_t next = boundaries[currentIndex].to;
            if (next == start) break;
            current = next;
            uint64_t nextKey = (uint64_t(root) << 32) | uint64_t(current);
            auto it = std::lower_bound(boundaries.begin(), boundaries.end(), nextKey,
                                       [](const BoundaryDir& edge, uint64_t value) { return edge.key < value; });
            if (it == boundaries.end() || it->key != nextKey) {
                if (std::getenv("GSB_DEBUG_MERGE")) std::fprintf(stderr, "missing boundary key root=%u current=%u boundaries=%zu\n", root, current, boundaries.size());
                return Status::InvalidResultTopology;
            }
            currentIndex = size_t(it - boundaries.begin());
        }
        if (loop.size() >= 3) loopsByRoot[root].push_back(std::move(loop));
    }
    ws.mergeTriangles.clear();
    ws.mergeTriangles.reserve(output.triangles.size());
    for (auto& entry : loopsByRoot) {
        uint32_t root = entry.first;
        if (std::getenv("GSB_DEBUG_MERGE"))
            std::fprintf(stderr, "cluster root=%u loops=%zu sizes:", root, entry.second.size());
        if (std::getenv("GSB_DEBUG_MERGE"))
            for (const auto& loop : entry.second) std::fprintf(stderr, " %zu", loop.size());
        if (std::getenv("GSB_DEBUG_MERGE")) std::fprintf(stderr, "\n");
        if (root >= output.triangles.size()) return Status::InternalError;
        const auto& rootTriangle = output.triangles[root];
        R3 normal = normalized3(cross3(fromDouble(output.vertices[rootTriangle[1]]) -
                                         fromDouble(output.vertices[rootTriangle[0]]),
                                     fromDouble(output.vertices[rootTriangle[2]]) -
                                         fromDouble(output.vertices[rootTriangle[0]])));
        if (length3(normal) == 0) return Status::DegenerateTriangle;
        std::vector<std::array<uint32_t, 3>> clusterTriangles;
        Status status = triangulateClusterLoops(entry.second, output, normal, clusterTriangles);
        if (status == Status::Ok && !clusterTriangles.empty()) {
            ws.mergeTriangles.insert(ws.mergeTriangles.end(), clusterTriangles.begin(), clusterTriangles.end());
        } else {
            if (std::getenv("GSB_DEBUG_MERGE")) std::fprintf(stderr, "triangulate failed root=%u status=%s\n", root, statusName(status));
            for (uint32_t tri = 0; tri < faceCount; ++tri)
                if (findRoot(tri) == root) ws.mergeTriangles.push_back(output.triangles[tri]);
        }
    }
    if (ws.mergeTriangles.empty()) return Status::InvalidResultTopology;
    output.triangles.swap(ws.mergeTriangles);
    ValidationReport mergedReport;
    Status mergedStatus = validateMesh(output, mergedReport, false, EngineConfig{});
    bool mergedTopologyOk = mergedStatus == Status::Ok && mergedReport.closed &&
                           mergedReport.manifoldEdges && mergedReport.consistentOrientation &&
                           mergedReport.manifoldVertices && mergedReport.componentEuler;
    if (!mergedTopologyOk) {
        if (std::getenv("GSB_DEBUG_MERGE"))
            std::fprintf(stderr, "merged topology rejected (%s); rolling back coplanar merge\n",
                        statusName(mergedStatus));
        output.triangles.swap(ws.mergeTriangles);
    }
    return Status::Ok;
}

} // namespace impl
} // namespace gsb
