#include "convex_intersection.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

namespace {

struct P {
    double x;
    double y;
    double z;
};

double dot(const P& a, const P& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
P sub(const P& a, const P& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
P add(const P& a, const P& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
P mul(const P& a, double s) { return {a.x * s, a.y * s, a.z * s}; }

std::vector<polytope::Halfspace> make_sphere(std::size_t count) {
    std::vector<polytope::Halfspace> hs;
    hs.reserve(count);
    std::mt19937_64 rng(0x51A7E);
    std::normal_distribution<double> gaussian(0.0, 1.0);
    while (hs.size() < count) {
        polytope::Vec3 n{gaussian(rng), gaussian(rng), gaussian(rng)};
        const double len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
        if (len < 1.0e-12) continue;
        hs.push_back({{n.x / len, n.y / len, n.z / len}, 1.0});
    }
    return hs;
}

std::vector<P> clip(const std::vector<P>& polygon,
                    const polytope::Halfspace& halfspace,
                    std::vector<P>& cap_points) {
    std::vector<P> out;
    const P n{halfspace.normal.x, halfspace.normal.y, halfspace.normal.z};
    for (std::size_t i = 0; i < polygon.size(); ++i) {
        const P& a = polygon[i];
        const P& b = polygon[(i + 1) % polygon.size()];
        const double da = dot(n, a) - halfspace.offset;
        const double db = dot(n, b) - halfspace.offset;
        if (da <= 0) out.push_back(a);
        if ((da < 0 && db > 0) || (da > 0 && db < 0)) {
            const double t = da / (da - db);
            const P p = add(a, mul(sub(b, a), t));
            out.push_back(p);
            cap_points.push_back(p);
        }
    }
    return out;
}

std::vector<std::vector<P>> initial_cube() {
    const double h = 2.0;
    const P v[8] = {{-h, -h, -h}, {h, -h, -h}, {h, h, -h}, {-h, h, -h},
                    {-h, -h, h},  {h, -h, h},  {h, h, h},  {-h, h, h}};
    return {{v[0], v[1], v[2], v[3]}, {v[4], v[5], v[6], v[7]},
            {v[0], v[1], v[5], v[4]}, {v[2], v[3], v[7], v[6]},
            {v[0], v[3], v[7], v[4]}, {v[1], v[2], v[6], v[5]}};
}

std::vector<P> make_cap(std::vector<P> points,
                        const polytope::Halfspace& halfspace) {
    std::vector<P> unique;
    for (const P& p : points) {
        bool found = false;
        for (const P& q : unique) {
            const P d = sub(p, q);
            if (dot(d, d) < 1.0e-18) {
                found = true;
                break;
            }
        }
        if (!found) unique.push_back(p);
    }
    if (unique.size() < 3) return {};
    P centroid{0, 0, 0};
    for (const P& p : unique) centroid = add(centroid, p);
    centroid = mul(centroid, 1.0 / static_cast<double>(unique.size()));
    const P n{halfspace.normal.x, halfspace.normal.y, halfspace.normal.z};
    const P axis = std::fabs(n.x) <= std::fabs(n.y) &&
                           std::fabs(n.x) <= std::fabs(n.z)
                       ? P{1, 0, 0}
                       : (std::fabs(n.y) <= std::fabs(n.z) ? P{0, 1, 0}
                                                          : P{0, 0, 1});
    P e1{dot(n, axis) * n.x - axis.x, dot(n, axis) * n.y - axis.y,
         dot(n, axis) * n.z - axis.z};
    const double e1len = std::sqrt(dot(e1, e1));
    e1 = mul(e1, 1.0 / e1len);
    // Negated cross product gives a stable in-plane second axis.
    const P e2{n.y * e1.z - n.z * e1.y, n.z * e1.x - n.x * e1.z,
               n.x * e1.y - n.y * e1.x};
    std::sort(unique.begin(), unique.end(), [&](const P& a, const P& b) {
        const P da = sub(a, centroid);
        const P db = sub(b, centroid);
        return std::atan2(dot(da, e2), dot(da, e1)) <
               std::atan2(dot(db, e2), dot(db, e1));
    });
    return unique;
}

}  // namespace

int main(int argc, char** argv) {
    std::size_t count = 5000;
    int repeats = 1;
    if (argc > 1) count = static_cast<std::size_t>(std::stoull(argv[1]));
    if (argc > 2) repeats = std::stoi(argv[2]);
    const auto halfspaces = make_sphere(count);

    double best = 1.0e100;
    std::size_t final_faces = 0;
    for (int repeat = 0; repeat < repeats; ++repeat) {
        const auto start = std::chrono::steady_clock::now();
        auto faces = initial_cube();
        for (const auto& halfspace : halfspaces) {
            std::vector<P> cap_points;
            std::vector<std::vector<P>> next;
            next.reserve(faces.size() + 1);
            for (const auto& face : faces) {
                std::vector<P> clipped = clip(face, halfspace, cap_points);
                if (clipped.size() >= 3) next.push_back(std::move(clipped));
            }
            std::vector<P> cap = make_cap(std::move(cap_points), halfspace);
            if (cap.size() >= 3) next.push_back(std::move(cap));
            faces = std::move(next);
        }
        const double elapsed =
            std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                          start)
                .count();
        best = std::min(best, elapsed);
        final_faces = faces.size();
    }
    std::printf("naive halfspaces=%zu faces=%zu best_seconds=%.9f\n", count,
                final_faces, best);
    return 0;
}
