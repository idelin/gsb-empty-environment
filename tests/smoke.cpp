#include "pgsb/exact_delaunay.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

int main() {
    std::vector<pgsb::Point2> points = {
        {0.0, 0.0}, {1.0, 0.0}, {0.0, 1.0}, {1.0, 1.0},
        {0.5, 0.25}, {0.25, 0.75},
    };
    pgsb::DelaunayTriangulation dt(points.size());
    if (!dt.build(points)) {
        std::printf("build failed: %d\n", static_cast<int>(dt.status()));
        return 1;
    }
    std::printf("triangles: %zu hull: %zu status: %d mem: %zu\n",
                dt.triangle_count(), dt.hull().size(), static_cast<int>(dt.status()),
                dt.memory_bytes());
    for (const auto& tri : dt.triangles()) {
        std::printf("%u %u %u\n", tri.a, tri.b, tri.c);
    }

    pgsb::PointLocation loc = dt.locate(0.4, 0.4);
    std::printf("locate: status=%d tri=%u w=(%.17g %.17g %.17g)\n",
                static_cast<int>(loc.status), loc.triangle, loc.w0, loc.w1, loc.w2);
    return 0;
}
