#include "pgsb/exact_delaunay.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <map>
#include <utility>
#include <vector>

using pgsb::Point2;

static bool validate_mesh(const pgsb::DelaunayTriangulation& dt, bool check_empty_circle) {
    const auto tris = dt.triangles();
    const auto pts = dt.points();
    if (tris.empty()) {
        return true;
    }

    std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint8_t> undirected;
    std::vector<std::uint32_t> degree(pts.size(), 0);
    std::uint32_t edge_count = 0;

    for (std::uint32_t t = 0; t < tris.size(); ++t) {
        const auto& tri = tris[t];
        const int s = pgsb::detail::orient2d_sign(
            pts[tri.a].x, pts[tri.a].y, pts[tri.b].x, pts[tri.b].y,
            pts[tri.c].x, pts[tri.c].y);
        if (s <= 0) {
            std::fprintf(stderr, "non-positive/uncertain orientation at triangle %u (%d)\n", t, s);
            return false;
        }
        degree[tri.a] = degree[tri.b] = degree[tri.c] = 1;
        for (int e = 0; e < 3; ++e) {
            const std::uint32_t u = tri[static_cast<std::size_t>(e)];
            const std::uint32_t v = tri[static_cast<std::size_t>((e + 1) % 3)];
            if (u == v) {
                std::fprintf(stderr, "degenerate index edge\n");
                return false;
            }
            std::pair<std::uint32_t, std::uint32_t> key =
                u < v ? std::make_pair(u, v) : std::make_pair(v, u);
            if (++undirected[key] > 2) {
                std::fprintf(stderr, "non-manifold edge %u-%u\n", key.first, key.second);
                return false;
            }
            ++edge_count;
        }

        if (check_empty_circle) {
            for (std::uint32_t d : dt.hull()) {
                if (pts[d].x == pts[tri.a].x && pts[d].y == pts[tri.a].y) continue;
                if (pts[d].x == pts[tri.b].x && pts[d].y == pts[tri.b].y) continue;
                if (pts[d].x == pts[tri.c].x && pts[d].y == pts[tri.c].y) continue;
                const int c = pgsb::detail::incircle_sign(
                    pts[tri.a].x, pts[tri.a].y, pts[tri.b].x, pts[tri.b].y,
                    pts[tri.c].x, pts[tri.c].y, pts[d].x, pts[d].y);
                if (c > 0) {
                    std::fprintf(stderr, "empty-circle violation tri %u point %u tri=(%u,%u,%u) p=(%.17g,%.17g) c=%d\n",
                                 t, d, tri.a, tri.b, tri.c, pts[d].x, pts[d].y, c);
                    return false;
                }
            }
            for (std::uint32_t d = 0; d < pts.size(); ++d) {
                if (pts[d].x == pts[tri.a].x && pts[d].y == pts[tri.a].y) continue;
                if (pts[d].x == pts[tri.b].x && pts[d].y == pts[tri.b].y) continue;
                if (pts[d].x == pts[tri.c].x && pts[d].y == pts[tri.c].y) continue;
                const int c = pgsb::detail::incircle_sign(
                    pts[tri.a].x, pts[tri.a].y, pts[tri.b].x, pts[tri.b].y,
                    pts[tri.c].x, pts[tri.c].y, pts[d].x, pts[d].y);
                if (c > 0) {
                    std::fprintf(stderr, "empty-circle violation2 tri %u point %u tri=(%u,%u,%u) p=(%.17g,%.17g) c=%d\n",
                                 t, d, tri.a, tri.b, tri.c, pts[d].x, pts[d].y, c);
                    return false;
                }
            }
        }
    }

    const std::size_t v = static_cast<std::size_t>(
        std::count(degree.begin(), degree.end(), std::uint32_t{1}));
    const std::size_t h = dt.hull().size();
    const std::size_t e = undirected.size();
    if (static_cast<std::int64_t>(v) - static_cast<std::int64_t>(e) +
            static_cast<std::int64_t>(tris.size()) != 1) {
        std::fprintf(stderr, "Euler count mismatch V=%zu E=%zu F=%zu H=%zu\n", v, e, tris.size(), h);
        return false;
    }
    (void)edge_count;

    for (std::size_t i = 0; i + 1 < h; ++i) {
        if (pgsb::detail::orient2d_sign(
                pts[dt.hull()[i]].x, pts[dt.hull()[i]].y,
                pts[dt.hull()[i + 1]].x, pts[dt.hull()[i + 1]].y,
                pts[dt.hull()[0]].x, pts[dt.hull()[0]].y) <= 0 &&
            i + 2 < h) {
            std::fprintf(stderr, "non-convex final hull at %zu\n", i);
            return false;
        }
    }
    return true;
}

static bool check_queries(const pgsb::DelaunayTriangulation& dt) {
    const auto tris = dt.triangles();
    const auto pts = dt.points();
    if (tris.empty()) return true;
    std::mt19937_64 rng(1234567);
    std::uniform_real_distribution<double> dist(0.0, 1.0);
    pgsb::LocatorWorkspace ws;

    for (int i = 0; i < 5000; ++i) {
        const auto& tri = tris[i % tris.size()];
        double wa = dist(rng);
        double wb = dist(rng);
        double wc = dist(rng);
        const double s = wa + wb + wc;
        wa /= s;
        wb /= s;
        wc /= s;
        const double x = wa * pts[tri.a].x + wb * pts[tri.b].x + wc * pts[tri.c].x;
        const double y = wa * pts[tri.a].y + wb * pts[tri.b].y + wc * pts[tri.c].y;
        const auto loc = dt.locate(x, y, ws);
        if (loc.status != pgsb::LocationStatus::Inside &&
            loc.status != pgsb::LocationStatus::Boundary) {
            std::fprintf(stderr, "query %d missed: %d\n", i, static_cast<int>(loc.status));
            return false;
        }
        const auto& found = tris[loc.triangle];
        const double rx = loc.w0 * pts[found.a].x + loc.w1 * pts[found.b].x +
                          loc.w2 * pts[found.c].x;
        const double ry = loc.w0 * pts[found.a].y + loc.w1 * pts[found.b].y +
                          loc.w2 * pts[found.c].y;
        const double err = std::hypot(rx - x, ry - y);
        if (!(err <= 2.0e-13) || loc.w0 < 0.0 || loc.w1 < 0.0 || loc.w2 < 0.0 ||
            !(std::abs(loc.w0 + loc.w1 + loc.w2 - 1.0) <= 2.0e-13)) {
            std::fprintf(stderr,
                         "bad barycentric err=%.17g w=(%.17g %.17g %.17g)\n",
                         err, loc.w0, loc.w1, loc.w2);
            return false;
        }
    }
    return true;
}

static int run_case(const char* name, std::vector<Point2> pts, bool circle_check = true) {
    pgsb::DelaunayTriangulation dt(pts.size());
    const bool ok = dt.build(pts);
    const bool mesh_ok = ok && validate_mesh(dt, circle_check);
    const bool query_ok = mesh_ok && check_queries(dt);
    std::printf("%-24s status=%-2d n=%-6zu u=%-6zu t=%-7zu h=%-5zu mesh=%s query=%s\n",
                name, static_cast<int>(dt.status()), dt.point_count(), dt.unique_point_count(),
                dt.triangle_count(), dt.hull().size(), mesh_ok ? "ok" : "FAIL",
                query_ok ? "ok" : "FAIL");
    return mesh_ok && query_ok ? 0 : 1;
}

int main() {
    int failures = 0;

    {
        std::vector<Point2> pts;
        std::mt19937_64 rng(42);
        std::uniform_real_distribution<double> d(-10.0, 10.0);
        for (int i = 0; i < 500; ++i) pts.push_back({d(rng), d(rng)});
        failures += run_case("uniform-500", pts);
    }
    {
        std::vector<Point2> pts;
        for (int i = 0; i < 64; ++i) {
            for (int j = 0; j < 64; ++j) {
                pts.push_back({static_cast<double>(i), static_cast<double>(j)});
            }
        }
        failures += run_case("integer-grid-4096", pts, false);
    }
    {
        std::vector<Point2> pts;
        for (int i = 0; i < 360; ++i) {
            const double a = static_cast<double>(i) * 0.017453292519943295;
            pts.push_back({std::cos(a), std::sin(a)});
        }
        failures += run_case("circle-360", pts, true);
    }
    {
        std::vector<Point2> pts;
        for (int i = 0; i < 400; ++i) {
            pts.push_back({static_cast<double>(i) * 2.0, 3.0});
        }
        for (int i = 0; i < 100; ++i) {
            pts.push_back({static_cast<double>(i) * 8.0, 10.0});
        }
        for (int i = 0; i < 100; ++i) {
            pts.push_back({static_cast<double>(i) * 8.0, 20.0 + (i % 3) * 1e-12});
        }
        failures += run_case("collinear-bands", pts);
    }
    {
        std::vector<Point2> pts;
        std::mt19937_64 rng(99);
        std::uniform_real_distribution<double> d(-1.0, 1.0);
        for (int i = 0; i < 300; ++i) {
            pts.push_back({d(rng), d(rng)});
            if (i % 3 == 0) pts.push_back(pts.back());
        }
        failures += run_case("duplicates", pts);
    }
    {
        std::vector<Point2> pts;
        for (int i = 0; i < 300; ++i) {
            const double a = 1e-9 * ((i * 37) % 101 - 50);
            pts.push_back({static_cast<double>(i % 20), static_cast<double>(i / 20)});
            pts.back().x += a;
            pts.back().y += a;
        }
        failures += run_case("near-degenerate", pts);
    }
    {
        std::vector<Point2> pts = {{0.0, 0.0}, {1.0, 0.0}, {0.0, 1.0}, {1.0, 1.0}, {0.5, 0.5}};
        failures += run_case("tiny-ok", pts);
        pts[2].x = std::nan("");
        pgsb::DelaunayTriangulation dt;
        if (dt.build(pts) || dt.status() != pgsb::BuildStatus::InvalidNonFinite) {
            std::fprintf(stderr, "non-finite input was not rejected\n");
            ++failures;
        }
    }
    {
        std::vector<Point2> pts = {{0.0, 0.0}, {1.0, 0.0}, {2.0, 0.0}, {0.0, 0.0}};
        pgsb::DelaunayTriangulation dt;
        if (!dt.build(pts) || dt.status() != pgsb::BuildStatus::DegenerateCollinear ||
            dt.triangle_count() != 0) {
            std::fprintf(stderr, "all-collinear handling failed\n");
            ++failures;
        }
        if (dt.locate(1.0, 0.0).status != pgsb::LocationStatus::Boundary ||
            dt.locate(3.0, 0.0).status != pgsb::LocationStatus::Outside) {
            std::fprintf(stderr, "all-collinear query handling failed\n");
            ++failures;
        }
    }
    {
        std::vector<Point2> pts = {{0.0, 0.0}};
        pgsb::DelaunayTriangulation dt;
        if (!dt.build(pts) || dt.status() != pgsb::BuildStatus::TooFewPoints) {
            std::fprintf(stderr, "single-point handling failed\n");
            ++failures;
        }
    }

    std::printf("failures: %d\n", failures);
    return failures == 0 ? 0 : 1;
}
