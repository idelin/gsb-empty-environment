#include "spherical_geometry/spherical_polygon.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#if defined(__APPLE__)
#include <sys/resource.h>
#endif

namespace {

spherical::Polygon localBox(double center_lon, double center_lat,
                            double half_width, double half_height) {
    spherical::Polygon polygon;
    const double w = center_lon - half_width;
    const double e = center_lon + half_width;
    const double s = center_lat - half_height;
    const double n = center_lat + half_height;
    polygon.exterior.vertices = {
        spherical::fromLonLatDegrees(w, s),
        spherical::fromLonLatDegrees(e, s),
        spherical::fromLonLatDegrees(e, n),
        spherical::fromLonLatDegrees(w, n)};
    return polygon;
}

double peakRssMiB() {
#if defined(__APPLE__)
    struct rusage usage {};
    getrusage(RUSAGE_SELF, &usage);
    return usage.ru_maxrss / (1024.0 * 1024.0);
#else
    return 0.0;
#endif
}

}  // namespace

int main(int argc, char** argv) {
    const int pairs = argc > 1 ? std::atoi(argv[1]) : 8000;
    const int vertices = argc > 2 ? std::atoi(argv[2]) : 4;
    std::mt19937_64 rng(0x9e3779b97f4a7c15ULL);
    std::uniform_real_distribution<double> lon(-180.0, 180.0);
    std::uniform_real_distribution<double> lat(-85.0, 85.0);

    std::vector<spherical::Polygon> a;
    std::vector<spherical::Polygon> b;
    a.reserve(pairs);
    b.reserve(pairs);
    const double half_width = vertices > 4 ? 0.05 : 0.5;
    const double half_height = vertices > 4 ? 0.05 : 0.5;
    for (int i = 0; i < pairs; ++i) {
        const double base_lon = i % 2 == 0 ? lon(rng) : 179.0 - 0.2 * (i % 5);
        const double base_lat = i % 3 == 0 ? 84.0 - 0.2 * (i % 5) : lat(rng);
        auto first = localBox(base_lon, base_lat, half_width, half_height);
        auto second = localBox(base_lon + half_width * 0.35,
                               base_lat + half_height * 0.2,
                               half_width, half_height);
        if (vertices > 4) {
            for (int k = 0; k < vertices - 4; ++k) {
                const double angle = 2.0 * 3.14159265358979323846 * k /
                                     static_cast<double>(vertices - 4);
                spherical::Polygon hole;
                for (int j = 0; j < 4; ++j) {
                    const double theta = angle + j * 1.5707963267948966;
                    hole.exterior.vertices.push_back(
                        spherical::fromLonLatDegrees(
                            base_lon + 0.2 * std::cos(theta),
                            base_lat + 0.2 * std::sin(theta)));
                }
                first.holes.push_back(std::move(hole.exterior));
            }
        }
        a.push_back(std::move(first));
        b.push_back(std::move(second));
    }

    double checksum = 0.0;
    std::size_t rings = 0;
    const auto start = std::chrono::steady_clock::now();
    double prepare_time = 0.0;
    double overlay_time = 0.0;
    for (int i = 0; i < pairs; ++i) {
        const auto prep_start = std::chrono::steady_clock::now();
        const spherical::PreparedPolygon prepared_a(a[i]);
        const spherical::PreparedPolygon prepared_b(b[i]);
        prepare_time +=
            std::chrono::duration<double>(
                std::chrono::steady_clock::now() - prep_start).count();
        if (prepared_a.valid()) checksum += prepared_a.area();
        if (prepared_b.valid()) checksum += prepared_b.area();
        const auto overlay_start = std::chrono::steady_clock::now();
        const auto result = spherical::intersect(prepared_a, prepared_b);
        overlay_time +=
            std::chrono::duration<double>(
                std::chrono::steady_clock::now() - overlay_start).count();
        if (result.ok()) {
            checksum += result.area;
            rings += result.rings.size();
        }
    }
    const auto stop = std::chrono::steady_clock::now();
    const double elapsed =
        std::chrono::duration<double>(stop - start).count();
    std::printf("pairs=%d vertices=%d elapsed=%.6f s rate=%.1f pairs/s "
                "rings=%zu checksum=%.17g peak_rss=%.1f MiB\n",
                pairs, vertices, elapsed, pairs / elapsed, rings, checksum,
                peakRssMiB());
    std::printf("prepare=%.6f s overlay=%.6f s\n", prepare_time, overlay_time);
    return 0;
}
