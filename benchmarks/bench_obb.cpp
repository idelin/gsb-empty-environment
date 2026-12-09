#include "gsb/obb/min_volume_obb.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <sys/resource.h>
#include <time.h>
#include <vector>

using gsb::obb::OBB;
using gsb::obb::Options;
using gsb::obb::Vec3;
using gsb::obb::solveMinimumVolumeOBB;
using gsb::obb::validateOBB;

namespace {

double dot3(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 cross3(const Vec3& a, const Vec3& b) {
    return {a.y * b.z - a.z * b.y,
            a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}

Vec3 normalized3(const Vec3& a) {
    const double length = std::sqrt(dot3(a, a));
    return a * (1.0 / length);
}

uint64_t thread_cpu_nanoseconds() {
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL +
           static_cast<uint64_t>(ts.tv_nsec);
}

struct Rng {
    uint64_t state = 0x123456789abcdef0ULL;

    explicit Rng(uint64_t seed) : state(seed ? seed : 1) {}

    double next_unit() {
        uint64_t x = state;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        state = x;
        return static_cast<double>(x >> 11) *
               (1.0 / 9007199254740992.0);
    }

    double range(double low, double high) {
        return low + (high - low) * next_unit();
    }
};

struct Rotation {
    Vec3 x{1, 0, 0};
    Vec3 y{0, 1, 0};
    Vec3 z{0, 0, 1};
};

Rotation make_rotation(Rng& rng) {
    const Vec3 axis = normalized3(
        Vec3{rng.range(-1, 1), rng.range(-1, 1), rng.range(-1, 1)});
    const double angle = rng.range(0.0, 6.283185307179586);
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    const Vec3 reference = std::abs(axis.z) < 0.9 ? Vec3{0, 0, 1}
                                                 : Vec3{1, 0, 0};
    Vec3 x = normalized3(cross3(reference, axis));
    Vec3 y = cross3(axis, x);
    // Rotate the fixed orthonormal frame around axis by Rodrigues.
    auto rotate = [&](const Vec3& v) {
        return v * c + cross3(axis, v) * s + axis * dot3(axis, v) * (1.0 - c);
    };
    Rotation result;
    result.x = normalized3(rotate(x));
    result.y = normalized3(rotate(y));
    result.z = normalized3(cross3(result.x, result.y));
    return result;
}

Vec3 transform(const Rotation& rotation, const Vec3& translation,
               const Vec3& local) {
    return translation + rotation.x * local.x + rotation.y * local.y +
           rotation.z * local.z;
}

void add_corners(std::vector<Vec3>& points, std::size_t count,
                 const Vec3& dimensions, const Rotation& rotation,
                 const Vec3& translation) {
    std::size_t index = 0;
    for (int sx : {-1, 1}) {
        for (int sy : {-1, 1}) {
            for (int sz : {-1, 1}) {
                if (index >= count) return;
                const Vec3 local{0.5 * sx * dimensions.x,
                                 0.5 * sy * dimensions.y,
                                 0.5 * sz * dimensions.z};
                points[index++] = transform(rotation, translation, local);
            }
        }
    }
}

void fill_box(std::vector<Vec3>& points, Rng& rng, const Vec3& dimensions,
              const Rotation& rotation, const Vec3& translation,
              double face_probability = 0.78) {
    add_corners(points, points.size(), dimensions, rotation, translation);
    for (std::size_t i = 8; i < points.size(); ++i) {
        Vec3 local;
        if (rng.next_unit() < face_probability) {
            const int face = static_cast<int>(rng.next_unit() * 6.0) % 6;
            const int axis = face / 2;
            const double sign = (face % 2 == 0) ? -1.0 : 1.0;
            local.x = rng.range(-0.5, 0.5) * dimensions.x;
            local.y = rng.range(-0.5, 0.5) * dimensions.y;
            local.z = rng.range(-0.5, 0.5) * dimensions.z;
            if (axis == 0) local.x = 0.5 * sign * dimensions.x;
            if (axis == 1) local.y = 0.5 * sign * dimensions.y;
            if (axis == 2) local.z = 0.5 * sign * dimensions.z;
        } else {
            local = Vec3{rng.range(-0.5, 0.5) * dimensions.x,
                         rng.range(-0.5, 0.5) * dimensions.y,
                         rng.range(-0.5, 0.5) * dimensions.z};
        }
        points[i] = transform(rotation, translation, local);
    }
}

void fill_plane(std::vector<Vec3>& points, Rng& rng, double length,
                double width, const Rotation& rotation,
                const Vec3& translation) {
    for (std::size_t i = 0; i < points.size(); ++i) {
        if (i < 4) {
            const int sx = (i & 1) ? 1 : -1;
            const int sy = (i & 2) ? 1 : -1;
            const Vec3 local{0.5 * sx * length, 0.5 * sy * width, 0.0};
            points[i] = transform(rotation, translation, local);
        } else {
            const Vec3 local{rng.range(-0.5, 0.5) * length,
                             rng.range(-0.5, 0.5) * width, 0.0};
            points[i] = transform(rotation, translation, local);
        }
    }
}

void fill_line(std::vector<Vec3>& points, Rng& rng, double length,
               const Rotation& rotation, const Vec3& translation) {
    for (std::size_t i = 0; i < points.size(); ++i) {
        const double t = (i < 2) ? (i == 0 ? -0.5 * length : 0.5 * length)
                                 : rng.range(-0.5, 0.5) * length;
        points[i] = translation + rotation.x * t;
    }
}

struct Polyhedron {
    std::vector<Vec3> vertices;
    std::vector<std::array<int, 3>> faces;
};

Polyhedron make_octahedron() {
    return {{{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0},
             {0, 0, 1}, {0, 0, -1}},
            {{0, 2, 4}, {2, 1, 4}, {1, 3, 4}, {3, 0, 4},
             {2, 0, 5}, {1, 2, 5}, {3, 1, 5}, {0, 3, 5}}};
}

Polyhedron make_tetrahedron() {
    return {{{1, 1, 1}, {1, -1, -1}, {-1, 1, -1}, {-1, -1, 1}},
            {{0, 1, 2}, {0, 3, 1}, {0, 2, 3}, {1, 3, 2}}};
}

Polyhedron make_hex_prism() {
    Polyhedron poly;
    for (int layer = 0; layer < 2; ++layer) {
        const double z = layer == 0 ? -0.5 : 0.5;
        for (int i = 0; i < 6; ++i) {
            const double angle = 2.0 * 3.141592653589793 * i / 6.0;
            poly.vertices.push_back({std::cos(angle), std::sin(angle), z});
        }
    }
    poly.faces.push_back({0, 1, 2});
    poly.faces.push_back({0, 2, 3});
    poly.faces.push_back({0, 3, 4});
    poly.faces.push_back({0, 4, 5});
    poly.faces.push_back({6, 8, 7});
    poly.faces.push_back({6, 9, 8});
    poly.faces.push_back({6, 10, 9});
    poly.faces.push_back({6, 11, 10});
    for (int i = 0; i < 6; ++i) {
        const int j = (i + 1) % 6;
        poly.faces.push_back({i, j, 6 + j});
        poly.faces.push_back({i, 6 + j, 6 + i});
    }
    return poly;
}

Polyhedron make_icosahedron() {
    const double phi = (1.0 + std::sqrt(5.0)) * 0.5;
    Polyhedron poly;
    poly.vertices = {
        {-1, phi, 0}, {1, phi, 0}, {-1, -phi, 0}, {1, -phi, 0},
        {0, -1, phi}, {0, 1, phi}, {0, -1, -phi}, {0, 1, -phi},
        {phi, 0, -1}, {phi, 0, 1}, {-phi, 0, -1}, {-phi, 0, 1}};
    poly.faces = {
        {0, 11, 5}, {0, 5, 1}, {0, 1, 7}, {0, 7, 10}, {0, 10, 11},
        {1, 5, 9}, {5, 11, 4}, {11, 10, 2}, {10, 7, 6}, {7, 1, 8},
        {3, 9, 4}, {3, 4, 2}, {3, 2, 6}, {3, 6, 8}, {3, 8, 9},
        {4, 9, 5}, {2, 4, 11}, {6, 2, 10}, {8, 6, 7}, {9, 8, 1}};
    return poly;
}

void fill_polyhedron(std::vector<Vec3>& points, Rng& rng,
                     const Polyhedron& poly, double scale,
                     const Rotation& rotation, const Vec3& translation) {
    const std::size_t vertex_count = std::min(points.size(), poly.vertices.size());
    for (std::size_t i = 0; i < vertex_count; ++i) {
        points[i] = transform(rotation, translation, poly.vertices[i] * scale);
    }
    for (std::size_t i = vertex_count; i < points.size(); ++i) {
        const auto& face = poly.faces[static_cast<std::size_t>(
            rng.next_unit() * static_cast<double>(poly.faces.size())) %
            poly.faces.size()];
        double u = rng.next_unit();
        double v = rng.next_unit();
        if (u + v > 1.0) {
            u = 1.0 - u;
            v = 1.0 - v;
        }
        const Vec3 a = poly.vertices[face[0]] * scale;
        const Vec3 b = poly.vertices[face[1]] * scale;
        const Vec3 c = poly.vertices[face[2]] * scale;
        const Vec3 local = a + (b - a) * u + (c - a) * v;
        points[i] = transform(rotation, translation, local);
    }
}

std::size_t parse_size(int argc, char** argv, const char* name,
                       std::size_t fallback) {
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == name && i + 1 < argc) {
            return static_cast<std::size_t>(std::strtoull(argv[i + 1], nullptr, 10));
        }
    }
    return fallback;
}

}  // namespace

int main(int argc, char** argv) {
    const int groups = static_cast<int>(parse_size(argc, argv, "--groups", 1500));
    const int start_group = static_cast<int>(parse_size(argc, argv, "--start", 0));
    const std::size_t min_points = parse_size(argc, argv, "--min", 20000);
    const std::size_t max_points = parse_size(argc, argv, "--max", 60000);
    const int samples_option = static_cast<int>(
        parse_size(argc, argv, "--samples", static_cast<std::size_t>(-1)));
    int kind_override = -1;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--kind" && i + 1 < argc) {
            kind_override = std::atoi(argv[i + 1]);
        }
    }
    const bool validate = [&] {
        for (int i = 1; i < argc; ++i) {
            if (std::string(argv[i]) == "--validate") return true;
        }
        return false;
    }();
    const bool verbose = [&] {
        for (int i = 1; i < argc; ++i) {
            if (std::string(argv[i]) == "--verbose") return true;
        }
        return false;
    }();
    const bool no_edge_sweep = [&] {
        for (int i = 1; i < argc; ++i) {
            if (std::string(argv[i]) == "--no-edge") return true;
        }
        return false;
    }();
    const bool no_local_refinement = [&] {
        for (int i = 1; i < argc; ++i) {
            if (std::string(argv[i]) == "--no-local") return true;
        }
        return false;
    }();

    std::vector<Vec3> points;
    points.reserve(max_points);
    std::vector<double> group_ms;
    group_ms.reserve(groups);

    double total_solve_seconds = 0.0;
    std::size_t total_points = 0;
    std::array<double, 12> kind_ms{};
    std::array<double, 12> kind_max_ms{};
    std::array<std::size_t, 12> kind_count{};
    std::array<std::size_t, 12> kind_points{};
    std::array<double, 12> kind_cpu_ms{};
    double total_solve_cpu_ms = 0.0;
    double worst_violation = 0.0;
    double worst_envelope_violation = 0.0;
    double worst_orthogonality = 0.0;
    int validation_failures = 0;

    const auto start_all = std::chrono::steady_clock::now();
    for (int group = start_group; group < start_group + groups; ++group) {
        Rng rng(0x9e3779b97f4a7c15ULL + static_cast<uint64_t>(group) *
                                      0xbf58476d1ce4e5b9ULL);
        const std::size_t count =
            min_points +
            static_cast<std::size_t>(rng.next_unit() *
                                     static_cast<double>(max_points - min_points + 1));
        points.resize(count);
        total_points += count;

        const int kind = kind_override >= 0 ? kind_override : group % 12;
        const Rotation rotation = make_rotation(rng);
        const Vec3 translation{rng.range(-1.0e7, 1.0e7),
                                rng.range(-1.0e7, 1.0e7),
                                rng.range(-1.0e7, 1.0e7)};

        switch (kind) {
            case 0:
                fill_box(points, rng, {1.0e6, 1.0, 1.0}, rotation, translation);
                break;
            case 1:
                fill_box(points, rng, {1000.0, 100.0, 1.0}, rotation, translation);
                break;
            case 2:
                fill_plane(points, rng, 1.0e6, 1.0e4, rotation, translation);
                break;
            case 3:
                fill_line(points, rng, 2.0e6, rotation, translation);
                break;
            case 4:
                fill_box(points, rng, {1.0e6, 1.0e6, 1.0}, rotation, translation);
                break;
            case 5: {
                Vec3 large_translation{
                    rng.range(-1.0e9, 1.0e9),
                    rng.range(-1.0e9, 1.0e9),
                    rng.range(-1.0e9, 1.0e9)};
                fill_box(points, rng, {1000.0, 10.0, 0.01}, rotation,
                         large_translation, 0.9);
                break;
            }
            case 6:
                fill_polyhedron(points, rng, make_octahedron(), 5.0e5,
                                rotation, translation);
                break;
            case 7:
                fill_polyhedron(points, rng, make_tetrahedron(), 8.0e5,
                                rotation, translation);
                break;
            case 8:
                fill_polyhedron(points, rng, make_hex_prism(), 4.0e5,
                                rotation, translation);
                break;
            case 9:
                fill_polyhedron(points, rng, make_icosahedron(), 3.0e5,
                                rotation, translation);
                break;
            case 10:
                fill_box(points, rng,
                         {rng.range(1.0e3, 1.0e6), rng.range(1.0, 1.0e3),
                          rng.range(1.0e-3, 1.0)},
                         rotation, translation, 0.55);
                break;
            default:
                fill_plane(points, rng, 5.0e5, 5.0e5, rotation, translation);
                break;
        }

        Options options;
        if (samples_option >= 0) options.edge_grid_samples = samples_option;
        if (no_edge_sweep) options.enable_edge_pair_sweep = false;
        if (no_local_refinement) options.enable_local_refinement = false;

        if (verbose) {
            std::fprintf(stderr, "start group=%d kind=%d n=%zu\n", group, kind, count);
        }
        const auto begin = std::chrono::steady_clock::now();
        const uint64_t cpu_begin = thread_cpu_nanoseconds();
        OBB box = solveMinimumVolumeOBB(points, options);
        const uint64_t cpu_end = thread_cpu_nanoseconds();
        const auto end = std::chrono::steady_clock::now();
        const double milliseconds =
            std::chrono::duration<double, std::milli>(end - begin).count();
        const double cpu_milliseconds =
            static_cast<double>(cpu_end - cpu_begin) / 1.0e6;
        total_solve_seconds += milliseconds * 1.0e-3;
        total_solve_cpu_ms += cpu_milliseconds;
        group_ms.push_back(milliseconds);
        kind_ms[kind] += milliseconds;
        kind_cpu_ms[kind] += cpu_milliseconds;
        kind_max_ms[kind] = std::max(kind_max_ms[kind], milliseconds);
        ++kind_count[kind];
        kind_points[kind] += count;
        if (verbose) {
            std::fprintf(stderr, "done group=%d kind=%d ms=%.3f\n", group, kind,
                         milliseconds);
        }

        if (validate) {
            const gsb::obb::ContainmentReport report =
                validateOBB(box, points.data(), points.size(), 1.0e-11);
            worst_violation = std::max(worst_violation,
                                       report.maximum_relative_violation);
            worst_envelope_violation = std::max(
                worst_envelope_violation,
                report.maximum_envelope_relative_violation);
            worst_orthogonality = std::max(worst_orthogonality,
                                           report.maximum_orthogonality_error);
            const bool numerically_valid =
                report.maximum_envelope_relative_violation <= 1.0e-11 &&
                report.maximum_orthogonality_error <= 1.0e-11 &&
                report.maximum_norm_error <= 1.0e-11;
            if (!numerically_valid) {
                ++validation_failures;
                std::fprintf(stderr,
                             "VALIDFAIL group=%d kind=%d n=%zu violation=%.17g orth=%.3e norm=%.3e\n",
                             group, kind, count, report.maximum_relative_violation,
                             report.maximum_orthogonality_error,
                             report.maximum_norm_error);
            }
        }
    }
    const auto end_all = std::chrono::steady_clock::now();
    const double wall_seconds =
        std::chrono::duration<double>(end_all - start_all).count();

    std::sort(group_ms.begin(), group_ms.end());
    const double median_ms = group_ms[group_ms.size() / 2];
    const double p95_ms = group_ms[static_cast<std::size_t>(
        0.95 * static_cast<double>(group_ms.size() - 1))];
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    const double peak_rss_mib = static_cast<double>(usage.ru_maxrss) / 1048576.0;

    std::printf("groups=%d points=%zu solve_ms=%.3f wall_including_generation_ms=%.3f\n",
                groups, total_points, total_solve_seconds * 1000.0,
                wall_seconds * 1000.0);
    std::printf("solve_cpu_ms=%.3f cpu_per_group_us=%.3f\n",
                total_solve_cpu_ms, total_solve_cpu_ms * 1000.0 / groups);
    std::printf("per_group_us=%.3f median_ms=%.4f p95_ms=%.4f points_per_second=%.3e\n",
                total_solve_seconds * 1.0e6 / groups, median_ms, p95_ms,
                total_points / total_solve_seconds);
    std::printf("peak_rss_mib=%.1f target_580ms=%s speedup_vs_32s=%.1fx\n",
                peak_rss_mib, total_solve_seconds <= 0.580 ? "PASS" : "FAIL",
                32.0 / total_solve_seconds);
    for (int kind = 0; kind < 12; ++kind) {
        if (kind_count[kind]) {
            std::printf("kind=%2d count=%3zu points=%9zu total_ms=%9.3f avg_ms=%8.3f max_ms=%8.3f\n",
                        kind, kind_count[kind], kind_points[kind], kind_ms[kind],
                        kind_ms[kind] / static_cast<double>(kind_count[kind]),
                        kind_max_ms[kind]);
            std::printf("         cpu_total_ms=%9.3f cpu_avg_ms=%8.3f\n",
                        kind_cpu_ms[kind],
                        kind_cpu_ms[kind] / static_cast<double>(kind_count[kind]));
        }
    }
    if (validate) {
        std::printf("validation_failures=%d worst_relative_violation=%.3e worst_orthogonality=%.3e\n",
                    validation_failures, worst_violation, worst_orthogonality);
        std::printf("worst_envelope_relative_violation=%.3e\n",
                    worst_envelope_violation);
    }
    return (total_solve_seconds <= 0.580 && validation_failures == 0) ? 0 : 1;
}
