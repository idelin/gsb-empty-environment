#include "scenes.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <string>
#include <vector>

using namespace gsb;
using namespace gsb_test;

namespace {

struct BenchScene {
    std::string name;
    NurbsSurface a;
    NurbsSurface b;
    IntersectionOptions options;
};

BenchScene makeScene(const std::string& name) {
    BenchScene scene;
    scene.name = name;
    if (name == "ring") {
        scene.a = makeUnitPlane(2);
        scene.b = makeRingSurface();
        scene.options.meshResolutionU = scene.options.meshResolutionV = 80;
        scene.options.traceSpacingFactor = 0.004;
    } else if (name == "saddle") {
        scene.a = makeUnitPlane(2);
        scene.b = makeSaddleSurface();
        scene.options.meshResolutionU = scene.options.meshResolutionV = 96;
        scene.options.singularProbeDirections = 128;
        scene.options.traceSpacingFactor = 0.003;
    } else if (name == "cusp") {
        scene.a = makeUnitPlane(3);
        scene.b = makeCuspSurface();
        scene.options.meshResolutionU = scene.options.meshResolutionV = 96;
        scene.options.singularProbeDirections = 160;
        scene.options.traceSpacingFactor = 0.003;
    } else if (name == "trim") {
        scene.a = makeUnitPlane(2);
        scene.b = makeRingSurface(0.20, 10.0, true);
        scene.a.trimLoops = scene.b.trimLoops;
        scene.options.meshResolutionU = scene.options.meshResolutionV = 96;
        scene.options.traceSpacingFactor = 0.0035;
    } else if (name == "highorder") {
        scene.a = makeHighOrderRationalPlane(false);
        scene.b = makeHighOrderRationalPlane(true);
        scene.options.meshResolutionU = scene.options.meshResolutionV = 48;
    } else {
        scene.name = "saddle";
        scene.a = makeUnitPlane(2);
        scene.b = makeSaddleSurface();
        scene.options.meshResolutionU = scene.options.meshResolutionV = 96;
        scene.options.singularProbeDirections = 128;
        scene.options.traceSpacingFactor = 0.003;
    }
    return scene;
}

double median(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    const size_t middle = values.size() / 2;
    if (values.size() % 2) return values[middle];
    return 0.5 * (values[middle - 1] + values[middle]);
}

double percentile(std::vector<double> values, double fraction) {
    std::sort(values.begin(), values.end());
    const size_t index = std::min(values.size() - 1,
                                  static_cast<size_t>(fraction * static_cast<double>(values.size() - 1)));
    return values[index];
}

void runScene(const std::string& name, int iterations) {
    BenchScene scene = makeScene(name);
    Workspace workspace;
    IntersectionResult result;

    for (int warmup = 0; warmup < 5; ++warmup) {
        SolveStatus status = intersectSurfaces(scene.a, scene.b, scene.options,
                                              workspace, result);
        if (status != SolveStatus::Ok) {
            std::printf("scene=%s warmup failed status=%d error=%s\n",
                        name.c_str(), static_cast<int>(status), result.error.c_str());
            return;
        }
    }

    std::vector<double> times;
    times.reserve(static_cast<size_t>(iterations));
    SolveStatus lastStatus = SolveStatus::Ok;
    for (int iteration = 0; iteration < iterations; ++iteration) {
        const auto begin = std::chrono::steady_clock::now();
        lastStatus = intersectSurfaces(scene.a, scene.b, scene.options,
                                       workspace, result);
        const auto end = std::chrono::steady_clock::now();
        times.push_back(std::chrono::duration<double, std::milli>(end - begin).count());
        if (lastStatus != SolveStatus::Ok) break;
    }

    double maxRelativeError = 0.0;
    size_t sampleCount = 0;
    for (const IntersectionCurve& curve : result.curves) {
        sampleCount += curve.samples.size();
        for (const CorrespondenceSample& sample : curve.samples) {
            maxRelativeError = std::max(maxRelativeError, sample.relativeError);
        }
    }
    const double minTime = *std::min_element(times.begin(), times.end());
    const double maxTime = *std::max_element(times.begin(), times.end());
    const double medianTime = median(times);
    const double p95Time = percentile(times, 0.95);
    std::printf("BENCH scene=%s iterations=%d status=%d curves=%zu nodes=%zu edges=%zu contacts=%zu samples=%zu "
                "min_ms=%.3f median_ms=%.3f p95_ms=%.3f max_ms=%.3f max_relative_error=%.3e within_380_median=%s\n",
                name.c_str(), static_cast<int>(times.size()), static_cast<int>(lastStatus),
                result.curves.size(), result.nodes.size(), result.edges.size(),
                result.contacts.size(), sampleCount, minTime, medianTime, p95Time, maxTime,
                maxRelativeError, medianTime <= 380.0 ? "yes" : "no");
}

} // namespace

int main(int argc, char** argv) {
    std::string scene = "saddle";
    int iterations = 51;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--scene" && i + 1 < argc) scene = argv[++i];
        else if (argument == "--iterations" && i + 1 < argc) iterations = std::atoi(argv[++i]);
    }
    if (iterations < 1) iterations = 1;
    if (scene == "all") {
        for (const char* name : {"ring", "saddle", "cusp", "trim", "highorder"}) {
            runScene(name, iterations);
        }
    } else {
        runScene(scene, iterations);
    }
    return 0;
}
