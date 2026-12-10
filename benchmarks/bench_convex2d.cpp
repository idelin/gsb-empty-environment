#include "gsb/convex2d.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

#if defined(__APPLE__) || defined(__linux__)
#include <sys/resource.h>
#endif

using namespace gsb::conv2d;
using Point = Vec2<double>;

namespace {

struct SplitMix64 {
    std::uint64_t state;
    explicit SplitMix64(std::uint64_t seed) : state(seed) {}

    std::uint64_t nextU64() {
        std::uint64_t value = (state += 0x9e3779b97f4a7c15ULL);
        value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
        value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
        return value ^ (value >> 31);
    }

    double uniform(double low, double high) {
        double unit = static_cast<double>(nextU64() >> 11) *
                      (1.0 / 9007199254740992.0);
        return low + (high - low) * unit;
    }

    int integer(int low, int high) {
        if (high <= low) {
            return low;
        }
        return low + static_cast<int>(nextU64() %
                                      static_cast<std::uint64_t>(high - low + 1));
    }
};

struct Config {
    std::uint64_t seed = 0x5153423244324431ULL;
    long long pairs = 1'000'000;
    int minVertices = 32;
    int maxVertices = 1024;
    std::string profile = "log";
    std::string mode = "distance";
    std::string kernel = "raw";
    int verify = 200;
    long long baselinePairs = 2000;
    bool runBaseline = true;
    bool quiet = false;
};

double peakRssMegabytes() {
#if defined(__APPLE__) || defined(__linux__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) {
        return -1.0;
    }
#if defined(__APPLE__)
    return static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
    return static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif
#else
    return -1.0;
#endif
}

int chooseCount(SplitMix64& rng, const Config& config) {
    int low = config.minVertices;
    int high = std::max(low, config.maxVertices);
    if (config.profile == "log") {
        double u = rng.uniform(0.0, 1.0);
        double value = static_cast<double>(low) *
                       std::exp(u * std::log(static_cast<double>(high) / low));
        return std::clamp(static_cast<int>(std::round(value)), low, high);
    }
    if (config.profile == "range") {
        double u = rng.uniform(0.0, 1.0);
        if (u < 0.60) {
            return rng.integer(low, std::min(high, 64));
        }
        if (u < 0.85) {
            return rng.integer(std::max(low, 65), std::min(high, 256));
        }
        if (u < 0.97) {
            return rng.integer(std::max(low, 257), std::min(high, 1024));
        }
        return rng.integer(std::max(low, 1025), high);
    }
    return rng.integer(low, high);
}

void appendEllipse(std::vector<Point>& output, int count, double scale,
                   double aspectX, double aspectY, double rotation,
                   Point center, double phase) {
    const double pi = std::acos(-1.0);
    double cosine = std::cos(rotation);
    double sine = std::sin(rotation);
    for (int i = 0; i < count; ++i) {
        double angle = phase + 2.0 * pi * i / count;
        double localX = std::cos(angle) * scale * aspectX;
        double localY = std::sin(angle) * scale * aspectY;
        output.push_back({
            center.x + localX * cosine - localY * sine,
            center.y + localX * sine + localY * cosine
        });
    }
}

struct ShapeInfo {
    Point center;
    double radius;
};

ShapeInfo makeShape(std::uint64_t pairSeed, int which, const Config& config,
                    std::vector<Point>& output) {
    SplitMix64 rng(pairSeed + static_cast<std::uint64_t>(which) *
                              0x9e3779b97f4a7c15ULL);
    int total = chooseCount(rng, config);
    double scale = rng.uniform(2.0, 22.0);
    double aspectX = rng.uniform(0.45, 1.8);
    double aspectY = rng.uniform(0.45, 1.8);
    double rotation = rng.uniform(0.0, 2.0 * std::acos(-1.0));
    Point center{rng.uniform(-4.0, 4.0), rng.uniform(-4.0, 4.0)};
    double phase = rng.uniform(0.0, 2.0 * std::acos(-1.0));

    output.clear();
    output.reserve(static_cast<std::size_t>(total));

    bool denseCollinear = total >= 10 && rng.nextU64() % 100 < 35;
    if (denseCollinear) {
        int cornerMaximum = std::min(12, total - 2);
        int cornerCount = rng.integer(3, std::max(3, cornerMaximum));
        std::vector<Point> cornerPoints;
        cornerPoints.reserve(static_cast<std::size_t>(cornerCount));
        appendEllipse(cornerPoints, cornerCount, scale, aspectX, aspectY, rotation,
                      center, phase);

        int extra = total - cornerCount;
        int baseInsertions = extra / cornerCount;
        int remainder = extra % cornerCount;
        for (int i = 0; i < cornerCount; ++i) {
            output.push_back(cornerPoints[i]);
            int insertions = baseInsertions + (i < remainder ? 1 : 0);
            const Point& start = cornerPoints[i];
            const Point& finish = cornerPoints[(i + 1) % cornerCount];
            for (int j = 1; j <= insertions; ++j) {
                double t = static_cast<double>(j) / (insertions + 1);
                output.push_back({
                    start.x + (finish.x - start.x) * t,
                    start.y + (finish.y - start.y) * t
                });
            }
        }
    } else {
        appendEllipse(output, total, scale, aspectX, aspectY, rotation,
                      center, phase);
    }

    double radius = 1.0;
    for (const Point& point : output) {
        radius = std::max(radius, std::hypot(point.x - center.x,
                                           point.y - center.y));
    }
    return {center, radius};
}

void makePair(long long index, const Config& config,
              std::vector<Point>& first, std::vector<Point>& second) {
    std::uint64_t pairSeed = config.seed +
                            static_cast<std::uint64_t>(index) *
                                0xd1b54a32d192ed03ULL;
    ShapeInfo firstInfo = makeShape(pairSeed, 0, config, first);
    ShapeInfo secondInfo = makeShape(pairSeed, 1, config, second);

    SplitMix64 placementRng(pairSeed ^ 0xabcdef1234567890ULL);
    double angle = placementRng.uniform(0.0, 2.0 * std::acos(-1.0));
    Point desiredCenter;
    if (config.mode == "distance") {
        double gap = placementRng.uniform(0.05, 20.0);
        double centerDistance = firstInfo.radius + secondInfo.radius + gap;
        desiredCenter = {
            firstInfo.center.x + std::cos(angle) * centerDistance,
            firstInfo.center.y + std::sin(angle) * centerDistance
        };
    } else {
        double centerDistance = placementRng.uniform(
            0.0, firstInfo.radius + secondInfo.radius + 10.0);
        desiredCenter = {
            firstInfo.center.x + std::cos(angle) * centerDistance,
            firstInfo.center.y + std::sin(angle) * centerDistance
        };
    }

    Point shift = desiredCenter - secondInfo.center;
    for (Point& point : second) {
        point.x += shift.x;
        point.y += shift.y;
    }
}

double runOptimized(const Config& config, double& maxError, long double& checksum,
                    double& generationSeconds, double& kernelSeconds) {
    std::vector<Point> first;
    std::vector<Point> second;
    maxError = 0;
    checksum = 0;
    generationSeconds = 0;
    kernelSeconds = 0;

    auto begin = std::chrono::steady_clock::now();
    for (long long i = 0; i < config.pairs; ++i) {
        auto generationBegin = std::chrono::steady_clock::now();
        makePair(i, config, first, second);
        auto generationEnd = std::chrono::steady_clock::now();
        generationSeconds += std::chrono::duration<double>(generationEnd - generationBegin).count();

        auto kernelBegin = std::chrono::steady_clock::now();
        PairSolution solution = solvePair(std::span<const Point>(first),
                                          std::span<const Point>(second));
        auto kernelEnd = std::chrono::steady_clock::now();
        kernelSeconds += std::chrono::duration<double>(kernelEnd - kernelBegin).count();
        if (!solution.valid) {
            std::cerr << "Invalid generated pair " << i << ": "
                      << solution.message << '\n';
            ValidationReport firstReport = validateConvexPolygon(
                std::span<const Point>(first));
            ValidationReport secondReport = validateConvexPolygon(
                std::span<const Point>(second));
            std::cerr << "first report valid=" << firstReport.valid
                      << " code=" << static_cast<int>(firstReport.code)
                      << " index=" << firstReport.index
                      << " message=" << firstReport.message << '\n';
            std::cerr << "second report valid=" << secondReport.valid
                      << " code=" << static_cast<int>(secondReport.code)
                      << " index=" << secondReport.index
                      << " message=" << secondReport.message << '\n';
            std::exit(2);
        }

        if (config.mode == "distance") {
            checksum += static_cast<long double>(solution.distance);
            if (i < config.verify) {
                Real reference = bruteForceDistance(std::span<const Point>(first),
                                                     std::span<const Point>(second));
                maxError = std::max(maxError,
                                    static_cast<double>(std::fabs(solution.distance - reference)));
            }
        } else {
            checksum += solution.collision ? solution.penetrationDepth : solution.distance;
        }
    }
    auto end = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(end - begin).count();
}

double runBaselineDistance(const Config& config, long double& checksum,
                           double& generationSeconds, double& kernelSeconds) {
    std::vector<Point> first;
    std::vector<Point> second;
    checksum = 0;
    generationSeconds = 0;
    kernelSeconds = 0;

    auto begin = std::chrono::steady_clock::now();
    for (long long i = 0; i < config.pairs; ++i) {
        auto generationBegin = std::chrono::steady_clock::now();
        makePair(i, config, first, second);
        auto generationEnd = std::chrono::steady_clock::now();
        generationSeconds += std::chrono::duration<double>(generationEnd - generationBegin).count();

        auto kernelBegin = std::chrono::steady_clock::now();
        Real distance = bruteForceDistance(std::span<const Point>(first),
                                           std::span<const Point>(second));
        auto kernelEnd = std::chrono::steady_clock::now();
        kernelSeconds += std::chrono::duration<double>(kernelEnd - kernelBegin).count();
        checksum += distance;
    }
    auto end = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(end - begin).count();
}

double runPrepared(const Config& config, double& maxError, long double& checksum,
                   double& generationSeconds, double& prepareSeconds,
                   double& solveSeconds) {
    std::vector<Point> first;
    std::vector<Point> second;
    maxError = 0;
    checksum = 0;
    generationSeconds = prepareSeconds = solveSeconds = 0;

    auto begin = std::chrono::steady_clock::now();
    for (long long i = 0; i < config.pairs; ++i) {
        auto generationBegin = std::chrono::steady_clock::now();
        makePair(i, config, first, second);
        auto generationEnd = std::chrono::steady_clock::now();
        generationSeconds += std::chrono::duration<double>(generationEnd - generationBegin).count();

        auto prepareBegin = std::chrono::steady_clock::now();
        auto firstPolygon = ConvexPolygon<double>::create(first);
        auto secondPolygon = ConvexPolygon<double>::create(second);
        auto prepareEnd = std::chrono::steady_clock::now();
        prepareSeconds += std::chrono::duration<double>(prepareEnd - prepareBegin).count();
        if (!firstPolygon.has_value() || !secondPolygon.has_value()) {
            std::cerr << "Prepared invalid generated pair " << i << '\n';
            std::exit(2);
        }

        auto solveBegin = std::chrono::steady_clock::now();
        PairSolution solution = solvePair(*firstPolygon, *secondPolygon);
        auto solveEnd = std::chrono::steady_clock::now();
        solveSeconds += std::chrono::duration<double>(solveEnd - solveBegin).count();
        if (!solution.valid) {
            std::cerr << "Prepared solve invalid pair " << i << ": "
                      << solution.message << '\n';
            std::exit(2);
        }

        checksum += static_cast<long double>(solution.distance);
        if (i < config.verify) {
            Real reference = bruteForceDistance(std::span<const Point>(first),
                                                 std::span<const Point>(second));
            maxError = std::max(maxError,
                                static_cast<double>(std::fabs(solution.distance - reference)));
        }
    }
    auto end = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(end - begin).count();
}

int parseArguments(int argc, char** argv, Config& config) {
    for (int i = 1; i < argc; ++i) {
        std::string argument = argv[i];
        auto needValue = [&](const std::string& name) -> const char* {
            if (i + 1 >= argc) {
                std::cerr << "Missing value for " << name << '\n';
                std::exit(1);
            }
            return argv[++i];
        };
        if (argument == "--pairs") {
            config.pairs = std::strtoll(needValue(argument), nullptr, 10);
        } else if (argument == "--seed") {
            config.seed = static_cast<std::uint64_t>(
                std::strtoull(needValue(argument), nullptr, 10));
        } else if (argument == "--min") {
            config.minVertices = std::atoi(needValue(argument));
        } else if (argument == "--max") {
            config.maxVertices = std::atoi(needValue(argument));
        } else if (argument == "--profile") {
            config.profile = needValue(argument);
        } else if (argument == "--mode") {
            config.mode = needValue(argument);
        } else if (argument == "--kernel") {
            config.kernel = needValue(argument);
        } else if (argument == "--baseline-pairs") {
            config.baselinePairs = std::strtoll(needValue(argument), nullptr, 10);
        } else if (argument == "--no-baseline") {
            config.runBaseline = false;
        } else if (argument == "--verify") {
            config.verify = std::atoi(needValue(argument));
        } else if (argument == "--help" || argument == "-h") {
            std::cout << "Usage: gsb_benchmark [--pairs N] [--seed S] "
                         "[--min K] [--max K] [--profile uniform|log|range] "
                         "[--mode distance|mixed] [--kernel raw|prepared] "
                         "[--baseline-pairs N] [--no-baseline] [--verify K]\n";
            return 1;
        } else {
            std::cerr << "Unknown argument: " << argument << '\n';
            return 1;
        }
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    Config config;
    if (parseArguments(argc, argv, config) != 0) {
        return 0;
    }
    if (config.pairs <= 0 || config.minVertices < 3 || config.maxVertices < config.minVertices) {
        std::cerr << "Invalid benchmark configuration\n";
        return 1;
    }

    std::cout << std::fixed << std::setprecision(6);
    std::cout << "GSB convex2d benchmark\n";
    std::cout << "pairs=" << config.pairs
              << " vertices=" << config.minVertices << ".." << config.maxVertices
              << " profile=" << config.profile << " mode=" << config.mode
              << " kernel=" << config.kernel
              << " seed=" << config.seed << '\n';

    if (config.kernel == "prepared") {
        double preparedError = 0;
        long double preparedChecksum = 0;
        double generationSeconds = 0;
        double prepareSeconds = 0;
        double solveSeconds = 0;
        double totalSeconds = runPrepared(config, preparedError, preparedChecksum,
                                         generationSeconds, prepareSeconds, solveSeconds);
        std::cout << "prepared_total_seconds=" << totalSeconds
                  << " throughput=" << static_cast<double>(config.pairs) / totalSeconds
                  << " pairs/s\n";
        std::cout << "generation_seconds=" << generationSeconds
                  << " prepare_seconds=" << prepareSeconds
                  << " prepare_throughput="
                  << static_cast<double>(config.pairs) / prepareSeconds << " polygons? pairs/s\n";
        std::cout << "solve_seconds=" << solveSeconds
                  << " solve_throughput="
                  << static_cast<double>(config.pairs) / solveSeconds << " pairs/s\n";
        std::cout << "checksum=" << static_cast<double>(preparedChecksum)
                  << " max_reference_error_first=" << std::scientific
                  << preparedError << std::fixed << '\n';
        std::cout << "peak_rss_mib=" << peakRssMegabytes() << '\n';
        return 0;
    }

    double optimizedError = 0;
    long double optimizedChecksum = 0;
    double optimizedGeneration = 0;
    double optimizedKernel = 0;
    double optimizedSeconds = runOptimized(config, optimizedError, optimizedChecksum,
                                         optimizedGeneration, optimizedKernel);
    std::cout << "optimized_seconds=" << optimizedSeconds
              << " throughput=" << static_cast<double>(config.pairs) / optimizedSeconds
              << " pairs/s\n";
    std::cout << "optimized_generation_seconds=" << optimizedGeneration
              << " kernel_seconds=" << optimizedKernel
              << " kernel_throughput=" << static_cast<double>(config.pairs) / optimizedKernel
              << " pairs/s\n";
    std::cout << "optimized_checksum=" << static_cast<double>(optimizedChecksum)
              << " max_reference_error_first=" << std::scientific
              << optimizedError << std::fixed << '\n';

    if (config.mode == "distance" && config.runBaseline && config.baselinePairs > 0) {
        Config baselineConfig = config;
        baselineConfig.pairs = std::min(config.pairs, config.baselinePairs);
        baselineConfig.verify = 0;

        long double baselineChecksum = 0;
        double baselineGeneration = 0;
        double baselineKernel = 0;
        double baselineSeconds = runBaselineDistance(baselineConfig, baselineChecksum,
                                                     baselineGeneration, baselineKernel);

        double optimizedKernelPerPair = optimizedKernel / static_cast<double>(config.pairs);
        double baselineKernelPerPair =
            baselineKernel / static_cast<double>(baselineConfig.pairs);
        double kernelSpeedup = baselineKernelPerPair / optimizedKernelPerPair;
        double endToEndSpeedup =
            (baselineSeconds / static_cast<double>(baselineConfig.pairs)) /
            (optimizedSeconds / static_cast<double>(config.pairs));
        double estimatedFullBaselineKernelSeconds =
            baselineKernel * static_cast<double>(config.pairs) /
            static_cast<double>(baselineConfig.pairs);

        std::cout << "baseline_subset_pairs=" << baselineConfig.pairs << '\n';
        std::cout << "baseline_edge_pair_seconds=" << baselineSeconds
                  << " throughput="
                  << static_cast<double>(baselineConfig.pairs) / baselineSeconds
                  << " pairs/s\n";
        std::cout << "baseline_generation_seconds=" << baselineGeneration
                  << " baseline_kernel_seconds=" << baselineKernel
                  << " baseline_kernel_throughput="
                  << static_cast<double>(baselineConfig.pairs) / baselineKernel
                  << " pairs/s\n";
        std::cout << "kernel_speedup_per_pair=" << kernelSpeedup << "x\n";
        std::cout << "end_to_end_speedup_per_pair=" << endToEndSpeedup << "x\n";
        std::cout << "estimated_full_million_baseline_kernel_seconds="
                  << estimatedFullBaselineKernelSeconds << '\n';
        std::cout << "baseline_checksum=" << static_cast<double>(baselineChecksum) << '\n';
        std::cout << "target_speedup_35x=" << (kernelSpeedup >= 35.0 ? "PASS" : "FAIL") << '\n';
    } else if (config.mode == "distance") {
        std::cout << "baseline comparison skipped\n";
    }

    std::cout << "peak_rss_mib=" << peakRssMegabytes() << '\n';
    return 0;
}
