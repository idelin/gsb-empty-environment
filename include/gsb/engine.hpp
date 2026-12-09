#pragma once

#include "gsb/result.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <numeric>
#include <utility>

namespace gsb {

constexpr int kFlagSurfaceBoundaryA = 1 << 0;
constexpr int kFlagSurfaceBoundaryB = 1 << 1;
constexpr int kFlagSingular = 1 << 2;
constexpr int kFlagOccupancy = 1 << 3;
constexpr int kFlagMaxSteps = 1 << 4;

namespace detail {

inline double nowMilliseconds() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double, std::milli>(clock::now().time_since_epoch()).count();
}

inline bool solveLinear2(double a00, double a01, double a10, double a11,
                        double b0, double b1, double& x0, double& x1) {
    const double determinant = a00 * a11 - a01 * a10;
    const double scale = std::max({1.0, std::abs(a00 * a11), std::abs(a01 * a10)});
    if (!(std::abs(determinant) > 1.0e-18 * scale) || !finite_double(determinant)) return false;
    x0 = (b0 * a11 - a01 * b1) / determinant;
    x1 = (a00 * b1 - b0 * a10) / determinant;
    return finite_double(x0) && finite_double(x1);
}

inline bool solveLinear3(double matrix[3][3], double rhs[3], double solution[3]) {
    for (int col = 0; col < 3; ++col) {
        int pivot = col;
        double best = std::abs(matrix[col][col]);
        for (int row = col + 1; row < 3; ++row) {
            const double value = std::abs(matrix[row][col]);
            if (value > best) { best = value; pivot = row; }
        }
        if (!(best > 1.0e-18)) return false;
        if (pivot != col) {
            for (int k = 0; k < 3; ++k) std::swap(matrix[col][k], matrix[pivot][k]);
            std::swap(rhs[col], rhs[pivot]);
        }
        for (int row = col + 1; row < 3; ++row) {
            const double factor = matrix[row][col] / matrix[col][col];
            if (factor == 0.0) continue;
            matrix[row][col] = 0.0;
            for (int k = col + 1; k < 3; ++k)
                matrix[row][k] -= factor * matrix[col][k];
            rhs[row] -= factor * rhs[col];
        }
    }
    for (int i = 2; i >= 0; --i) {
        double value = rhs[i];
        for (int k = i + 1; k < 3; ++k) value -= matrix[i][k] * solution[k];
        solution[i] = value / matrix[i][i];
        if (!finite_double(solution[i])) return false;
    }
    return true;
}

inline bool solveLinear4(double matrix[4][4], double rhs[4], double solution[4]) {
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        double best = std::abs(matrix[col][col]);
        for (int row = col + 1; row < 4; ++row) {
            const double value = std::abs(matrix[row][col]);
            if (value > best) { best = value; pivot = row; }
        }
        if (!(best > 1.0e-18)) return false;
        if (pivot != col) {
            for (int k = 0; k < 4; ++k) std::swap(matrix[col][k], matrix[pivot][k]);
            std::swap(rhs[col], rhs[pivot]);
        }
        for (int row = col + 1; row < 4; ++row) {
            const double factor = matrix[row][col] / matrix[col][col];
            if (factor == 0.0) continue;
            matrix[row][col] = 0.0;
            for (int k = col + 1; k < 4; ++k) {
                matrix[row][k] -= factor * matrix[col][k];
            }
            rhs[row] -= factor * rhs[col];
        }
    }
    for (int i = 3; i >= 0; --i) {
        double value = rhs[i];
        for (int k = i + 1; k < 4; ++k) value -= matrix[i][k] * solution[k];
        solution[i] = value / matrix[i][i];
        if (!finite_double(solution[i])) return false;
    }
    return true;
}

inline int countNonzeroKnotSpans(const std::vector<double>& knots, int degree, int controlCount) {
    int count = 0;
    for (int s = degree; s < controlCount; ++s) {
        if (knots[static_cast<size_t>(s + 1)] - knots[static_cast<size_t>(s)] > 0.0) ++count;
    }
    return count;
}

inline void tessellateSurface(const NurbsSurface& surface, int requestedU, int requestedV,
                             std::vector<Vec3>& positions, std::vector<Vec2>& uv,
                             std::vector<int>& triangles) {
    const int resolutionU = clamp_double(requestedU, 8, 256);
    const int resolutionV = clamp_double(requestedV, 8, 256);
    positions.clear();
    uv.clear();
    triangles.clear();
    positions.reserve(static_cast<size_t>((resolutionU + 1) * (resolutionV + 1)));
    uv.reserve(static_cast<size_t>((resolutionU + 1) * (resolutionV + 1)));
    triangles.reserve(static_cast<size_t>(2 * resolutionU * resolutionV * 3));

    const Vec2 domainU = surface.domainU();
    const Vec2 domainV = surface.domainV();
    for (int iu = 0; iu <= resolutionU; ++iu) {
        const double u = domainU.x + (domainU.y - domainU.x) *
                         static_cast<double>(iu) / static_cast<double>(resolutionU);
        for (int iv = 0; iv <= resolutionV; ++iv) {
            const double v = domainV.x + (domainV.y - domainV.x) *
                             static_cast<double>(iv) / static_cast<double>(resolutionV);
            const SurfaceEvaluation eval = evaluateSurface(surface, u, v, false);
            positions.push_back(eval.valid ? eval.position : Vec3{u, v, 0.0});
            uv.push_back(Vec2{u, v});
        }
    }
    const int row = resolutionV + 1;
    for (int iu = 0; iu < resolutionU; ++iu) {
        for (int iv = 0; iv < resolutionV; ++iv) {
            const int a = iu * row + iv;
            const int b = a + 1;
            const int c = a + row;
            const int d = c + 1;
            triangles.push_back(a); triangles.push_back(c); triangles.push_back(d);
            triangles.push_back(a); triangles.push_back(d); triangles.push_back(b);
        }
    }
}

inline Box3 triangleBounds(const Vec3* points) {
    Box3 box;
    for (int i = 0; i < 3; ++i) box.add(points[i]);
    return box;
}

inline bool boxesOverlap(const Box3& a, const Box3& b, double eps) {
    return a.min.x <= b.max.x + eps && a.max.x >= b.min.x - eps &&
           a.min.y <= b.max.y + eps && a.max.y >= b.min.y - eps &&
           a.min.z <= b.max.z + eps && a.max.z >= b.min.z - eps;
}

inline int buildBvhRecursive(Workspace& workspace, const std::vector<Vec3>& positions,
                             const std::vector<int>& triangles, int begin, int end,
                             std::vector<Workspace::BvhNode>& nodes) {
    const int nodeId = static_cast<int>(nodes.size());
    nodes.push_back(Workspace::BvhNode{});
    Box3 bounds;
    Vec3 centroidMin{std::numeric_limits<double>::infinity(),
                     std::numeric_limits<double>::infinity(),
                     std::numeric_limits<double>::infinity()};
    Vec3 centroidMax{-std::numeric_limits<double>::infinity(),
                     -std::numeric_limits<double>::infinity(),
                     -std::numeric_limits<double>::infinity()};
    for (int k = begin; k < end; ++k) {
        const int triangle = workspace.bvhOrder[static_cast<size_t>(k)];
        const int base = triangle * 3;
        Vec3 corners[3] = {positions[static_cast<size_t>(triangles[base])],
                           positions[static_cast<size_t>(triangles[base + 1])],
                           positions[static_cast<size_t>(triangles[base + 2])]};
        bounds.add(triangleBounds(corners));
        const Vec3 centroid = (corners[0] + corners[1] + corners[2]) * (1.0 / 3.0);
        centroidMin.x = std::min(centroidMin.x, centroid.x);
        centroidMin.y = std::min(centroidMin.y, centroid.y);
        centroidMin.z = std::min(centroidMin.z, centroid.z);
        centroidMax.x = std::max(centroidMax.x, centroid.x);
        centroidMax.y = std::max(centroidMax.y, centroid.y);
        centroidMax.z = std::max(centroidMax.z, centroid.z);
    }
    nodes[static_cast<size_t>(nodeId)].bounds = bounds;
    if (end - begin == 1) {
        nodes[static_cast<size_t>(nodeId)].triangle =
            workspace.bvhOrder[static_cast<size_t>(begin)];
        return nodeId;
    }
    const Vec3 spread = centroidMax - centroidMin;
    int axis = 0;
    if (spread.y > spread.x) axis = 1;
    if (spread.z > spread[axis]) axis = 2;
    std::sort(workspace.bvhOrder.begin() + begin, workspace.bvhOrder.begin() + end,
              [&, axis](int leftTriangle, int rightTriangle) {
                  const int lb = leftTriangle * 3;
                  const int rb = rightTriangle * 3;
                  const Vec3 lc = (positions[static_cast<size_t>(triangles[lb])] +
                                   positions[static_cast<size_t>(triangles[lb + 1])] +
                                   positions[static_cast<size_t>(triangles[lb + 2])]) *
                                  (1.0 / 3.0);
                  const Vec3 rc = (positions[static_cast<size_t>(triangles[rb])] +
                                   positions[static_cast<size_t>(triangles[rb + 1])] +
                                   positions[static_cast<size_t>(triangles[rb + 2])]) *
                                  (1.0 / 3.0);
                  return lc[axis] < rc[axis];
              });
    const int middle = (begin + end) / 2;
    const int left = buildBvhRecursive(workspace, positions, triangles, begin, middle, nodes);
    const int right = buildBvhRecursive(workspace, positions, triangles, middle, end, nodes);
    nodes[static_cast<size_t>(nodeId)].left = left;
    nodes[static_cast<size_t>(nodeId)].right = right;
    return nodeId;
}

inline void buildBvh(Workspace& workspace, const std::vector<Vec3>& positions,
                     const std::vector<int>& triangles, std::vector<Workspace::BvhNode>& nodes) {
    nodes.clear();
    workspace.bvhOrder.clear();
    const int triangleCount = static_cast<int>(triangles.size() / 3);
    workspace.bvhOrder.resize(static_cast<size_t>(triangleCount));
    std::iota(workspace.bvhOrder.begin(), workspace.bvhOrder.end(), 0);
    nodes.reserve(static_cast<size_t>(std::max(1, 2 * triangleCount - 1)));
    if (triangleCount > 0) {
        buildBvhRecursive(workspace, positions, triangles, 0, triangleCount, nodes);
    }
}

struct TriangleGeometry {
    Vec3 position[3];
    Vec2 uv[3];
};

inline TriangleGeometry makeTriangleGeometry(const std::vector<Vec3>& positions,
                                             const std::vector<Vec2>& uvs,
                                             const std::vector<int>& triangles, int triangleId) {
    TriangleGeometry result;
    const int base = triangleId * 3;
    for (int k = 0; k < 3; ++k) {
        const int vertex = triangles[static_cast<size_t>(base + k)];
        result.position[k] = positions[static_cast<size_t>(vertex)];
        result.uv[k] = uvs[static_cast<size_t>(vertex)];
    }
    return result;
}

inline bool segmentTriangleHit(const Vec3& p0, const Vec3& p1, const TriangleGeometry& tri,
                               double scale, double& parameter, Vec3& hit, Vec3& barycentric) {
    const Vec3 a = tri.position[0];
    const Vec3 b = tri.position[1];
    const Vec3 c = tri.position[2];
    const Vec3 edge1 = b - a;
    const Vec3 edge2 = c - a;
    const Vec3 normal = edge1.cross(edge2);
    const double areaScale = normal.norm();
    const Vec3 direction = p1 - p0;
    const double denominator = normal.dot(direction);
    const double denomEps = 1.0e-13 * areaScale * direction.norm();
    if (!(areaScale > 0.0) || std::abs(denominator) <= denomEps) return false;
    const double planeNumerator = normal.dot(a - p0);
    const double t = planeNumerator / denominator;
    const double parameterEps = 1.0e-10;
    if (t < -parameterEps || t > 1.0 + parameterEps || !finite_double(t)) return false;
    parameter = clamp_double(t, 0.0, 1.0);
    hit = p0 + direction * parameter;
    const Vec3 v2 = hit - a;
    const double dot00 = edge1.dot(edge1);
    const double dot01 = edge1.dot(edge2);
    const double dot11 = edge2.dot(edge2);
    const double dot20 = v2.dot(edge1);
    const double dot21 = v2.dot(edge2);
    const double denominatorBary = dot00 * dot11 - dot01 * dot01;
    if (!(std::abs(denominatorBary) > 1.0e-24 * scale * scale * scale * scale)) return false;
    const double beta = (dot11 * dot20 - dot01 * dot21) / denominatorBary;
    const double gamma = (dot00 * dot21 - dot01 * dot20) / denominatorBary;
    const double alpha = 1.0 - beta - gamma;
    const double baryEps = 1.0e-9;
    if (alpha < -baryEps || beta < -baryEps || gamma < -baryEps) return false;
    barycentric = Vec3{clamp_double(alpha, 0.0, 1.0),
                       clamp_double(beta, 0.0, 1.0),
                       clamp_double(gamma, 0.0, 1.0)};
    return true;
}

inline Vec2 interpolateTriangleUv(const TriangleGeometry& tri, const Vec3& barycentric) {
    return tri.uv[0] * barycentric.x + tri.uv[1] * barycentric.y + tri.uv[2] * barycentric.z;
}

inline Vec2 interpolateSegmentUv(const Vec2& a, const Vec2& b, double t) {
    return a * (1.0 - t) + b * t;
}

struct TriangleHitSeed {
    Vec3 point;
    Vec2 uvA;
    Vec2 uvB;
};

inline void collectTriangleIntersectionSeeds(const TriangleGeometry& triangleA,
                                             const TriangleGeometry& triangleB,
                                             double scale,
                                             std::vector<TriangleHitSeed>& output) {
    TriangleHitSeed hits[6];
    int count = 0;
    auto addHit = [&](const Vec3& point, const Vec2& uvA, const Vec2& uvB) {
        for (int i = 0; i < count; ++i) {
            if ((hits[i].point - point).norm() <= 1.0e-10 * scale) return;
        }
        if (count < 6) hits[count++] = {point, uvA, uvB};
    };
    for (int edge = 0; edge < 3; ++edge) {
        const int next = (edge + 1) % 3;
        double t = 0.0;
        Vec3 hit;
        Vec3 bary;
        if (segmentTriangleHit(triangleA.position[edge], triangleA.position[next],
                               triangleB, scale, t, hit, bary)) {
            const Vec2 uvA = interpolateSegmentUv(triangleA.uv[edge], triangleA.uv[next], t);
            const Vec2 uvB = interpolateTriangleUv(triangleB, bary);
            addHit(hit, uvA, uvB);
        }
    }
    for (int edge = 0; edge < 3; ++edge) {
        const int next = (edge + 1) % 3;
        double t = 0.0;
        Vec3 hit;
        Vec3 bary;
        if (segmentTriangleHit(triangleB.position[edge], triangleB.position[next],
                               triangleA, scale, t, hit, bary)) {
            const Vec2 uvB = interpolateSegmentUv(triangleB.uv[edge], triangleB.uv[next], t);
            const Vec2 uvA = interpolateTriangleUv(triangleA, bary);
            addHit(hit, uvA, uvB);
        }
    }
    for (int i = 0; i < count; ++i) output.push_back(hits[i]);
}

inline double closestPointOnSegment(const Vec3& point, const Vec3& a, const Vec3& b,
                                   double& parameter, Vec3& closest) {
    const Vec3 direction = b - a;
    const double length2 = direction.norm2();
    if (!(length2 > 0.0)) {
        parameter = 0.0;
        closest = a;
        return (point - a).norm();
    }
    parameter = clamp_double((point - a).dot(direction) / length2, 0.0, 1.0);
    closest = a + direction * parameter;
    return (point - closest).norm();
}

inline double closestPointOnTriangle(const Vec3& point, const TriangleGeometry& triangle,
                                    Vec3& closest, Vec3& barycentric) {
    const Vec3 a = triangle.position[0];
    const Vec3 b = triangle.position[1];
    const Vec3 c = triangle.position[2];
    const Vec3 edge1 = b - a;
    const Vec3 edge2 = c - a;
    const Vec3 normal = edge1.cross(edge2);
    const double area2 = normal.norm2();
    if (area2 > 0.0) {
        const double t = normal.dot(a - point) / normal.dot(normal);
        const Vec3 projected = point + normal * t;
        const Vec3 v2 = projected - a;
        const double dot00 = edge1.dot(edge1);
        const double dot01 = edge1.dot(edge2);
        const double dot11 = edge2.dot(edge2);
        const double dot20 = v2.dot(edge1);
        const double dot21 = v2.dot(edge2);
        const double den = dot00 * dot11 - dot01 * dot01;
        if (std::abs(den) > 1.0e-24) {
            const double beta = (dot11 * dot20 - dot01 * dot21) / den;
            const double gamma = (dot00 * dot21 - dot01 * dot20) / den;
            const double alpha = 1.0 - beta - gamma;
            if (alpha >= -1.0e-10 && beta >= -1.0e-10 && gamma >= -1.0e-10) {
                closest = projected;
                barycentric = Vec3{clamp_double(alpha, 0, 1),
                                    clamp_double(beta, 0, 1),
                                    clamp_double(gamma, 0, 1)};
                return (point - closest).norm();
            }
        }
    }
    double best = std::numeric_limits<double>::infinity();
    for (int edge = 0; edge < 3; ++edge) {
        const int next = (edge + 1) % 3;
        double t = 0.0;
        Vec3 q;
        const double distance = closestPointOnSegment(point, triangle.position[edge],
                                                     triangle.position[next], t, q);
        if (distance < best) {
            best = distance;
            closest = q;
            barycentric = Vec3{};
            barycentric[edge] = 1.0 - t;
            barycentric[next] = t;
        }
    }
    return best;
}

inline double closestSegments(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d,
                             double& s, double& t, Vec3& pointA, Vec3& pointB) {
    const Vec3 d1 = b - a;
    const Vec3 d2 = d - c;
    const Vec3 r = a - c;
    const double aa = d1.dot(d1);
    const double bb = d1.dot(d2);
    const double cc = d1.dot(r);
    const double ee = d2.dot(d2);
    const double ff = d2.dot(r);
    const double denominator = aa * ee - bb * bb;
    if (denominator > 1.0e-24 * std::max(1.0, aa * ee)) {
        s = clamp_double((bb * ff - cc * ee) / denominator, 0.0, 1.0);
    } else {
        s = 0.0;
    }
    t = ee > 0.0 ? (bb * s + ff) / ee : 0.0;
    if (t < 0.0) {
        t = 0.0;
        s = aa > 0.0 ? clamp_double(-cc / aa, 0.0, 1.0) : 0.0;
    } else if (t > 1.0) {
        t = 1.0;
        s = aa > 0.0 ? clamp_double((bb - cc) / aa, 0.0, 1.0) : 0.0;
    }
    pointA = a + d1 * s;
    pointB = c + d2 * t;
    return (pointA - pointB).norm();
}

struct TriangleClosest {
    double distance = std::numeric_limits<double>::infinity();
    Vec3 pointA;
    Vec3 pointB;
    Vec2 uvA;
    Vec2 uvB;
};

inline TriangleClosest triangleClosestPair(const TriangleGeometry& triangleA,
                                          const TriangleGeometry& triangleB) {
    TriangleClosest best;
    for (int k = 0; k < 3; ++k) {
        Vec3 closest;
        Vec3 bary;
        const double distance = closestPointOnTriangle(triangleA.position[k], triangleB, closest, bary);
        if (distance < best.distance) {
            best.distance = distance;
            best.pointA = triangleA.position[k];
            best.pointB = closest;
            best.uvA = triangleA.uv[k];
            best.uvB = interpolateTriangleUv(triangleB, bary);
        }
    }
    for (int k = 0; k < 3; ++k) {
        Vec3 closest;
        Vec3 bary;
        const double distance = closestPointOnTriangle(triangleB.position[k], triangleA, closest, bary);
        if (distance < best.distance) {
            best.distance = distance;
            best.pointA = closest;
            best.pointB = triangleB.position[k];
            best.uvA = interpolateTriangleUv(triangleA, bary);
            best.uvB = triangleB.uv[k];
        }
    }
    for (int edgeA = 0; edgeA < 3; ++edgeA) {
        const int nextA = (edgeA + 1) % 3;
        for (int edgeB = 0; edgeB < 3; ++edgeB) {
            const int nextB = (edgeB + 1) % 3;
            double s = 0.0, t = 0.0;
            Vec3 pa, pb;
            const double distance = closestSegments(triangleA.position[edgeA],
                                                    triangleA.position[nextA],
                                                    triangleB.position[edgeB],
                                                    triangleB.position[nextB],
                                                    s, t, pa, pb);
            if (distance < best.distance) {
                best.distance = distance;
                best.pointA = pa;
                best.pointB = pb;
                best.uvA = interpolateSegmentUv(triangleA.uv[edgeA], triangleA.uv[nextA], s);
                best.uvB = interpolateSegmentUv(triangleB.uv[edgeB], triangleB.uv[nextB], t);
            }
        }
    }
    return best;
}

} // namespace detail

} // namespace gsb
