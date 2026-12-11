#include "wtr/raycast.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
using wtr::Mesh;
using wtr::Ray;
using wtr::RayResult;
using wtr::Scene;
using wtr::TriangleIndices;
using wtr::Vec3;

struct Options {
    std::size_t triangles = 2'000'000;
    std::size_t rays = 1'000'000;
    std::size_t brute_rays = 64;
    std::uint64_t seed = 0x72f1d4a9b35c8e61ULL;
};

double seconds(Clock::time_point a, Clock::time_point b) {
    return std::chrono::duration<double>(b - a).count();
}

Vec3 sub(Vec3 a, Vec3 b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}

double dot(Vec3 a, Vec3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

bool brute_intersect(const Ray& ray, Vec3 a, Vec3 b, Vec3 c,
                     double& out_t) {
    const Vec3 e1 = sub(b, a);
    const Vec3 e2 = sub(c, a);
    const Vec3 p = cross(ray.direction, e2);
    const double det = dot(e1, p);
    if (det == 0.0) {
        return false;
    }
    const Vec3 tv = sub(ray.origin, a);
    const double inv = 1.0 / det;
    const double u = dot(tv, p) * inv;
    if (u < 0.0 || u > 1.0) {
        return false;
    }
    const Vec3 q = cross(tv, e1);
    const double v = dot(ray.direction, q) * inv;
    if (v < 0.0 || u + v > 1.0) {
        return false;
    }
    out_t = dot(e2, q) * inv;
    return out_t >= ray.t_min && out_t <= ray.t_max;
}

Mesh make_terrain(std::size_t requested_triangles, std::size_t& grid_width,
                  double& extent) {
    std::size_t cells = std::max<std::size_t>(1, requested_triangles / 2);
    grid_width =
        std::max<std::size_t>(1, static_cast<std::size_t>(
                                    std::floor(std::sqrt(
                                        static_cast<double>(cells)))));
    while (2 * grid_width * grid_width > requested_triangles &&
           grid_width > 1) {
        --grid_width;
    }
    extent = 200.0;

    Mesh mesh;
    mesh.vertices.resize((grid_width + 1) * (grid_width + 1));
    const double step = extent / static_cast<double>(grid_width);
    for (std::size_t y = 0; y <= grid_width; ++y) {
        for (std::size_t x = 0; x <= grid_width; ++x) {
            const double px = static_cast<double>(x) * step;
            const double py = static_cast<double>(y) * step;
            const double pz =
                0.015 * std::sin(px * 0.35) * std::cos(py * 0.27);
            mesh.vertices[y * (grid_width + 1) + x] = {px, py, pz};
        }
    }
    mesh.triangles.reserve(2 * grid_width * grid_width);
    for (std::size_t y = 0; y < grid_width; ++y) {
        for (std::size_t x = 0; x < grid_width; ++x) {
            const std::uint32_t v00 =
                static_cast<std::uint32_t>(y * (grid_width + 1) + x);
            const std::uint32_t v10 =
                static_cast<std::uint32_t>(y * (grid_width + 1) + x + 1);
            const std::uint32_t v01 =
                static_cast<std::uint32_t>((y + 1) * (grid_width + 1) + x);
            const std::uint32_t v11 =
                static_cast<std::uint32_t>((y + 1) * (grid_width + 1) + x + 1);
            mesh.triangles.push_back({v00, v10, v11});
            mesh.triangles.push_back({v00, v11, v01});
        }
    }
    return mesh;
}

std::vector<Ray> make_rays(std::size_t count, double extent, double max_z,
                           std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::uniform_real_distribution<double> position(-0.01, extent + 0.01);
    std::uniform_real_distribution<double> shear(-0.03, 0.03);
    std::vector<Ray> rays(count);
    for (Ray& ray : rays) {
        ray.origin = {position(rng), position(rng), max_z + 5.0};
        ray.direction = {shear(rng), shear(rng), -1.0};
        ray.t_min = 0.0;
        ray.t_max = max_z + 7.0;
    }
    return rays;
}

std::optional<Options> parse_options(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto next = [&]() -> std::optional<std::string> {
            if (i + 1 >= argc) {
                std::cerr << "missing value for " << arg << '\n';
                return std::nullopt;
            }
            return std::string(argv[++i]);
        };
        if (arg == "--help") {
            std::cout
                << "usage: wtr_bench [--triangles N] [--rays N]"
                   " [--brute-rays N] [--seed N]\n";
            return std::nullopt;
        }
        if (arg == "--triangles") {
            const auto value = next();
            if (!value) {
                return std::nullopt;
            }
            options.triangles = static_cast<std::size_t>(std::stoull(*value));
        } else if (arg == "--rays") {
            const auto value = next();
            if (!value) {
                return std::nullopt;
            }
            options.rays = static_cast<std::size_t>(std::stoull(*value));
        } else if (arg == "--brute-rays") {
            const auto value = next();
            if (!value) {
                return std::nullopt;
            }
            options.brute_rays = static_cast<std::size_t>(std::stoull(*value));
        } else if (arg == "--seed") {
            const auto value = next();
            if (!value) {
                return std::nullopt;
            }
            options.seed = std::stoull(*value);
        } else {
            std::cerr << "unknown option: " << arg << '\n';
            return std::nullopt;
        }
    }
    return options;
}

}  // namespace

int main(int argc, char** argv) {
    const auto parsed = parse_options(argc, argv);
    if (!parsed) {
        return EXIT_SUCCESS;
    }
    const Options options = *parsed;

    std::size_t grid_width = 0;
    double extent = 0.0;
    Mesh mesh = make_terrain(options.triangles, grid_width, extent);
    std::cout << "grid=" << grid_width << 'x' << grid_width
              << " triangles=" << mesh.triangles.size()
              << " vertices=" << mesh.vertices.size() << '\n';

    const double max_z = 0.02;
    const std::vector<Ray> rays =
        make_rays(options.rays, extent, max_z, options.seed);

    const std::size_t sample_count =
        std::min({options.brute_rays, rays.size(), mesh.triangles.size()});
    std::vector<std::uint64_t> reference_counts(sample_count, 0);
    std::vector<double> reference_first_t(sample_count,
                                          std::numeric_limits<double>::infinity());
    const auto brute_start = Clock::now();
    for (std::size_t r = 0; r < sample_count; ++r) {
        double first_t = std::numeric_limits<double>::infinity();
        for (const TriangleIndices& t : mesh.triangles) {
            double hit_t = 0.0;
            if (brute_intersect(rays[r], mesh.vertices[t.v0],
                                mesh.vertices[t.v1], mesh.vertices[t.v2],
                                hit_t)) {
                ++reference_counts[r];
                first_t = std::min(first_t, hit_t);
            }
        }
        reference_first_t[r] = first_t;
    }
    const auto brute_end = Clock::now();

    Scene scene;
    const auto build_start = Clock::now();
    const wtr::Status status = scene.build(std::move(mesh));
    const auto build_end = Clock::now();
    if (status != wtr::Status::ok) {
        std::cerr << "build failed: " << wtr::status_message(status) << '\n';
        return EXIT_FAILURE;
    }

    std::vector<RayResult> results(rays.size());
    const auto query_start = Clock::now();
    scene.intersect_batch(rays, results);
    const auto query_end = Clock::now();

    std::size_t accepted = 0;
    std::uint64_t total_hits = 0;
    for (const RayResult& result : results) {
        accepted += result.has_hit ? 1 : 0;
        total_hits += result.penetration_count;
    }

    std::size_t reference_mismatch = 0;
    std::uint64_t reference_hits = 0;
    for (std::size_t r = 0; r < sample_count; ++r) {
        reference_hits += reference_counts[r];
        const double first_t = reference_first_t[r];
        if (reference_counts[r] != results[r].penetration_count ||
            (!std::isinf(first_t) && results[r].has_hit &&
             std::abs(first_t - results[r].first_hit.t) >
                 1e-10 * std::max(1.0, std::abs(first_t)))) {
            ++reference_mismatch;
        }
    }

    const double query_time = seconds(query_start, query_end);
    const double brute_time = seconds(brute_start, brute_end);
    const double estimated_full_brute =
        sample_count == 0
            ? 0.0
            : brute_time * static_cast<double>(rays.size()) /
                  static_cast<double>(sample_count);
    const double speedup =
        query_time > 0.0
            ? estimated_full_brute / query_time
            : std::numeric_limits<double>::infinity();

    std::cout << std::fixed << std::setprecision(3);
    std::cout << "build_seconds=" << seconds(build_start, build_end) << '\n';
    std::cout << "query_seconds=" << query_time << '\n';
    std::cout << "rays=" << rays.size() << " rays_with_hit=" << accepted
              << " total_penetrations=" << total_hits << '\n';
    std::cout << "scene_bytes=" << scene.byte_size() << '\n';
    std::cout << "caller_ray_bytes="
              << rays.size() * sizeof(Ray) << '\n';
    std::cout << "caller_result_bytes="
              << results.size() * sizeof(RayResult) << '\n';
    std::cout << "brute_sample_rays=" << sample_count
              << " brute_sample_seconds=" << brute_time
              << " reference_hits=" << reference_hits
              << " reference_mismatches=" << reference_mismatch << '\n';
    std::cout << "estimated_full_bruteforce_seconds="
              << estimated_full_brute << '\n';
    std::cout << "estimated_speedup=" << speedup << "x\n";

    return reference_mismatch == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
