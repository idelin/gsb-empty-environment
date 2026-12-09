#include "gsb/gsb.hpp"
#include <chrono>
#include <cmath>
#include <cstdio>

using namespace gsb;

static NurbsSurface makeLarge(bool tilted, bool extremeWeights) {
    constexpr int degree = 5;
    constexpr int count = 205;
    NurbsSurface surface;
    surface.degreeU = surface.degreeV = degree;
    surface.controlU = surface.controlV = count;
    surface.knotsU.assign(static_cast<size_t>(degree + 1), 0.0);
    for (int k = 1; k <= 199; ++k) surface.knotsU.push_back(k / 200.0);
    surface.knotsU.insert(surface.knotsU.end(), static_cast<size_t>(degree + 1), 1.0);
    surface.knotsV = surface.knotsU;
    const int total = count * count;
    surface.weights.reserve(static_cast<size_t>(total));
    for (int index = 0; index < total; ++index) {
        const double fraction = static_cast<double>(index) / static_cast<double>(total - 1);
        surface.weights.push_back(extremeWeights ? std::pow(10.0, -3.0 + 6.0 * fraction) : 1.0);
    }
    surface.controlPoints.reserve(static_cast<size_t>(total));
    for (int i = 0; i < count; ++i) {
        const double x = static_cast<double>(i) / (count - 1);
        for (int j = 0; j < count; ++j) {
            const double y = static_cast<double>(j) / (count - 1);
            const double z = tilted ? 0.2 * (x - 0.5) : 0.0;
            surface.controlPoints.push_back(Vec3{x, y, z});
        }
    }
    return surface;
}

int main() {
    NurbsSurface a = makeLarge(false, true);
    NurbsSurface b = makeLarge(true, true);
    std::printf("validation A=%d B=%d knots=%zu controls=%zu weights=%zu\n",
                validateSurface(a).ok, validateSurface(b).ok, a.knotsU.size(),
                a.controlPoints.size(), a.weights.size());
    IntersectionOptions options;
    Workspace workspace;
    IntersectionResult result;
    for (int run = 0; run < 2; ++run) {
        const auto begin = std::chrono::steady_clock::now();
        SolveStatus status = intersectSurfaces(a, b, options, workspace, result);
        const auto end = std::chrono::steady_clock::now();
        double maxError = 0.0;
        size_t samples = 0;
        for (const auto& curve : result.curves) {
            samples += curve.samples.size();
            for (const auto& sample : curve.samples) maxError = std::max(maxError, sample.relativeError);
        }
        std::printf("run=%d status=%d wall_ms=%.2f solve_ms=%.2f curves=%zu nodes=%zu edges=%zu seeds=%d/%d samples=%zu maxErr=%.3e\n",
                    run, static_cast<int>(status),
                    std::chrono::duration<double, std::milli>(end - begin).count(),
                    result.solveMilliseconds, result.curves.size(), result.nodes.size(),
                    result.edges.size(), result.candidateSeedCount, result.refinedSeedCount,
                    samples, maxError);
    }
    return result.curves.empty() ? 1 : 0;
}
