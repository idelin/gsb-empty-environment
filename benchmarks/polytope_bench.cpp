#include "convex_intersection.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#if defined(__APPLE__) || defined(__linux__)
#include <sys/resource.h>
#endif

namespace {

double seconds_since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                         start)
        .count();
}

std::vector<polytope::Halfspace> make_case(std::size_t count, bool sphere) {
    std::vector<polytope::Halfspace> hs = {
        {{1, 0, 0}, 1},  {{-1, 0, 0}, 1}, {{0, 1, 0}, 1},
        {{0, -1, 0}, 1}, {{0, 0, 1}, 1},  {{0, 0, -1}, 1}};
    std::mt19937_64 rng(0x51A7E);
    std::uniform_real_distribution<double> component(-1.0, 1.0);
    std::uniform_real_distribution<double> offset(1.0, 1.5);
    while (hs.size() < count) {
        polytope::Vec3 n{component(rng), component(rng), component(rng)};
        const double norm = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
        if (norm < 1.0e-9) continue;
        n.x /= norm;
        n.y /= norm;
        n.z /= norm;
        hs.push_back({n, sphere ? 1.0 : offset(rng)});
    }
    return hs;
}

}  // namespace

int main(int argc, char** argv) {
    std::size_t count = 50000;
    int repeats = 5;
    bool sphere = false;
    if (argc > 1) count = static_cast<std::size_t>(std::stoull(argv[1]));
    if (argc > 2) repeats = std::stoi(argv[2]);
    if (argc > 3) sphere = std::string(argv[3]) == "sphere";
    const auto halfspaces = make_case(count, sphere);

    double best = 1.0e100;
    polytope::Result result;
    for (int i = 0; i < repeats; ++i) {
        const auto start = std::chrono::steady_clock::now();
        result = polytope::intersect(halfspaces);
        best = std::min(best, seconds_since(start));
    }
    std::printf(
        "halfspaces=%zu status=%s volume=%.17g vertices=%zu edges=%zu "
        "faces=%zu best_seconds=%.9f\n",
        count, polytope::status_name(result.status), result.volume,
        result.mesh.vertices.size(), result.mesh.edges.size(),
        result.mesh.faces.size(), best);
#if defined(__APPLE__) || defined(__linux__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
#if defined(__APPLE__)
        constexpr double kRssDivisor = 1024.0 * 1024.0;
#else
        constexpr double kRssDivisor = 1024.0;
#endif
        const double mib =
            static_cast<double>(usage.ru_maxrss) / kRssDivisor;
        std::printf("peak_rss_mib=%.3f\n", mib);
    }
#endif
    return result.is_error() ? 1 : 0;
}
