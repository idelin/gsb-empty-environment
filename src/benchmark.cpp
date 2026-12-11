#include "gsb/tridiagonal.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <utility>
#include <vector>
#include <cstdlib>

#if defined(__APPLE__) || defined(__linux__)
#include <sys/resource.h>
#endif

namespace {

using Clock = std::chrono::steady_clock;

double vectorNormDiagonal(const std::vector<double>& d, std::size_t n);

double elapsedSeconds(Clock::time_point start, Clock::time_point stop) {
    return std::chrono::duration<double>(stop - start).count();
}

double peakRssMiB() {
#if defined(__APPLE__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) return static_cast<double>(usage.ru_maxrss) / 1048576.0;
#elif defined(__linux__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) return static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif
    return -1.0;
}

std::pair<std::vector<double>, std::vector<double>> makeMatrix(const std::string& name,
                                                               std::size_t n) {
    std::vector<double> d(n, 0.0);
    std::vector<double> e(n == 0 ? 0 : n - 1, 0.0);
    std::mt19937_64 rng(0x47534231323334ULL ^ n);

    if (name == "path" || name == "constant") {
        for (double& value : d) value = -0.25;
        for (double& value : e) value = 1.0;
    } else if (name == "random") {
        std::uniform_real_distribution<double> dd(-10.0, 10.0);
        std::uniform_real_distribution<double> ee(-2.0, 2.0);
        for (double& value : d) value = dd(rng);
        for (double& value : e) value = ee(rng);
    } else if (name == "zero") {
        d.assign(n, 0.0);
        e.assign(n - 1, 0.0);
    } else if (name == "cluster-blocks") {
        for (std::size_t i = 0; i < n; ++i) d[i] = 0.0;
        for (std::size_t i = 0; i + 1 < n; ++i) {
            e[i] = (i % 2 == 0) ? 1.0e-13 : 0.0;
        }
    } else if (name == "close-diagonal") {
        for (std::size_t i = 0; i < n; ++i) {
            d[i] = 1.0 + static_cast<double>(i) * 1.0e-12;
        }
        for (std::size_t i = 0; i + 1 < n; ++i) e[i] = 1.0e-14;
    } else if (name == "wilkinson") {
        const double center = static_cast<double>(n / 2);
        for (std::size_t i = 0; i < n; ++i) d[i] = static_cast<double>(i) - center;
        for (double& value : e) value = 1.0;
    } else if (name == "scale15") {
        for (std::size_t i = 0; i < n; ++i) {
            d[i] = 1.0e6 * std::sin(0.013 * static_cast<double>(i) + 0.4);
        }
        for (std::size_t i = 0; i + 1 < n; ++i) {
            const double exponent = -12.0 + 15.0 * static_cast<double>(i) /
                                                    static_cast<double>(std::max<std::size_t>(1, n - 2));
            e[i] = (i % 2 == 0 ? 1.0 : -1.0) * std::pow(10.0, exponent);
        }
    } else {
        std::cerr << "Unknown benchmark case: " << name << '\n';
        std::exit(2);
    }
    return {std::move(d), std::move(e)};
}

class DiscardSink final : public gsb::EigenvectorSink {
public:
    std::uint64_t calls = 0;
    double checksum = 0.0;

    bool writeEigenvector(std::size_t outputIndex, std::size_t rankOneBased,
                          double eigenvalue, const double* vector, std::size_t order) override {
        (void)outputIndex;
        (void)rankOneBased;
        (void)eigenvalue;
        ++calls;
        checksum += vector[0] + vector[order - 1];
        for (std::size_t i = 0; i < order; i += 64) {
            if (!std::isfinite(vector[i])) return false;
        }
        return true;
    }
};

struct QualityMetrics {
    double maxNormError = 0.0;
    double maxGramError = 0.0;
    double maxRelativeResidual = 0.0;
};

QualityMetrics measureResult(const std::vector<double>& d,
                            const std::vector<double>& e,
                            const gsb::EigenResult& result) {
    QualityMetrics metrics;
    const std::size_t n = d.size();
    double scale = 0.0;
    for (double value : d) scale = std::max(scale, std::abs(value));
    for (double value : e) scale = std::max(scale, std::abs(value));
    if (scale == 0.0) scale = 1.0;

    for (std::size_t j = 0; j < result.count; ++j) {
        const double* v = result.eigenvectors.data() + j * n;
        double normSquared = 0.0;
        for (std::size_t i = 0; i < n; ++i) normSquared += v[i] * v[i];
        metrics.maxNormError = std::max(metrics.maxNormError, std::abs(std::sqrt(normSquared) - 1.0));

        double residualSquared = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            double residual = (d[i] - result.eigenvalues[j]) * v[i];
            if (i > 0) residual += e[i - 1] * v[i - 1];
            if (i + 1 < n) residual += e[i] * v[i + 1];
            residualSquared += residual * residual;
        }
        metrics.maxRelativeResidual =
            std::max(metrics.maxRelativeResidual, std::sqrt(residualSquared) / scale);

        for (std::size_t k = 0; k < j; ++k) {
            const double* q = result.eigenvectors.data() + k * n;
            double dot = 0.0;
            for (std::size_t i = 0; i < n; ++i) dot += v[i] * q[i];
            metrics.maxGramError = std::max(metrics.maxGramError, std::abs(dot));
        }
    }
    return metrics;
}

struct JacobiResult {
    std::vector<double> eigenvalues;
    double seconds = 0.0;
};

/// Deliberately simple dense cyclic Jacobi reference: O(n^3)-class work and
/// dense storage, used only as the naive performance baseline.
JacobiResult jacobiReference(const std::vector<double>& d,
                            const std::vector<double>& e,
                            std::size_t n) {
    std::vector<double> a(n * n, 0.0);
    for (std::size_t i = 0; i < n; ++i) a[i * n + i] = d[i];
    for (std::size_t i = 0; i + 1 < n; ++i) {
        a[i * n + (i + 1)] = e[i];
        a[(i + 1) * n + i] = e[i];
    }

    const auto start = Clock::now();
    for (int sweep = 0; sweep < 200; ++sweep) {
        double offDiagonalNorm = 0.0;
        for (std::size_t p = 0; p < n; ++p) {
            for (std::size_t q = p + 1; q < n; ++q) {
                const double apq = a[p * n + q];
                offDiagonalNorm += apq * apq;
                if (std::abs(apq) <= 1.0e-15) continue;
                const double tau = (a[q * n + q] - a[p * n + p]) / (2.0 * apq);
                double t;
                if (tau >= 0.0) {
                    t = 1.0 / (tau + std::sqrt(1.0 + tau * tau));
                } else {
                    t = -1.0 / (-tau + std::sqrt(1.0 + tau * tau));
                }
                const double c = 1.0 / std::sqrt(1.0 + t * t);
                const double s = t * c;

                const double app = a[p * n + p];
                const double aqq = a[q * n + q];
                a[p * n + p] = c * c * app - 2.0 * c * s * apq + s * s * aqq;
                a[q * n + q] = s * s * app + 2.0 * c * s * apq + c * c * aqq;
                a[p * n + q] = 0.0;
                a[q * n + p] = 0.0;

                for (std::size_t k = 0; k < n; ++k) {
                    if (k == p || k == q) continue;
                    const double akp = a[k * n + p];
                    const double akq = a[k * n + q];
                    const double newP = c * akp - s * akq;
                    const double newQ = s * akp + c * akq;
                    a[k * n + p] = a[p * n + k] = newP;
                    a[k * n + q] = a[q * n + k] = newQ;
                }
            }
        }
        if (std::sqrt(offDiagonalNorm) <= 1.0e-13 * std::max(1.0, vectorNormDiagonal(d, n))) break;
    }

    JacobiResult result;
    result.eigenvalues.resize(n);
    for (std::size_t i = 0; i < n; ++i) result.eigenvalues[i] = a[i * n + i];
    std::sort(result.eigenvalues.begin(), result.eigenvalues.end());
    result.seconds = elapsedSeconds(start, Clock::now());
    return result;
}

double vectorNormDiagonal(const std::vector<double>& d, std::size_t n) {
    double sum = 0.0;
    for (std::size_t i = 0; i < n; ++i) sum += d[i] * d[i];
    return std::sqrt(sum);
}

void printJsonLine(const std::string& caseName, std::size_t n, std::size_t returned,
                   double seconds, double rssMiB, const QualityMetrics* metrics) {
    std::cout << std::fixed << std::setprecision(6)
              << "{\"case\":\"" << caseName << "\",\"n\":" << n
              << ",\"returned\":" << returned
              << ",\"seconds\":" << seconds
              << ",\"peak_rss_mib\":" << rssMiB;
    if (metrics != nullptr) {
        std::cout << std::scientific << std::setprecision(3)
                  << ",\"max_norm_error\":" << metrics->maxNormError
                  << ",\"max_gram_error\":" << metrics->maxGramError
                  << ",\"max_relative_residual\":" << metrics->maxRelativeResidual;
    }
    std::cout << "}\n";
}

}  // namespace

int main(int argc, char** argv) {
    std::string caseName = argc > 1 ? argv[1] : "path";
    std::size_t n = argc > 2 ? static_cast<std::size_t>(std::stoull(argv[2])) : 1000;
    bool check = false;
    bool compareNaive = false;
    std::string rangeText;
    int repeats = 1;

    for (int i = 3; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--check") check = true;
        else if (argument == "--compare-naive") compareNaive = true;
        else if (argument.rfind("--range=", 0) == 0) rangeText = argument.substr(8);
        else if (argument.rfind("--repeats=", 0) == 0) {
            repeats = std::max(1, std::stoi(argument.substr(10)));
        } else {
            std::cerr << "Unknown benchmark option: " << argument << '\n';
            return 2;
        }
    }

    auto [d, e] = makeMatrix(caseName, n);
    gsb::SolveOptions options;
    if (!rangeText.empty()) {
        const std::size_t colon = rangeText.find(':');
        if (colon == std::string::npos) {
            std::cerr << "--range must be FIRST:LAST\n";
            return 2;
        }
        options.hasRange = true;
        options.range.first = std::stoull(rangeText.substr(0, colon));
        options.range.last = std::stoull(rangeText.substr(colon + 1));
    }

    if (compareNaive) {
        const auto ourStart = Clock::now();
        gsb::EigenResult ourResult;
        gsb::ErrorCode code = gsb::solveTridiagonal(d.data(), e.data(), n, options, ourResult);
        const double ourSeconds = elapsedSeconds(ourStart, Clock::now());
        if (code != gsb::ErrorCode::Ok) {
            std::cerr << "our solver failed: " << gsb::errorCodeName(code) << '\n';
            return 1;
        }
        JacobiResult jacobi = jacobiReference(d, e, n);
        QualityMetrics metrics{};
        const QualityMetrics* metricsPointer = nullptr;
        if (check) {
            metrics = measureResult(d, e, ourResult);
            metricsPointer = &metrics;
        }
        printJsonLine(caseName + "-ours", n, ourResult.count, ourSeconds,
                      peakRssMiB(), metricsPointer);
        printJsonLine(caseName + "-jacobi-naive", n, n, jacobi.seconds, peakRssMiB(), nullptr);
        std::cout << "speedup_vs_dense_jacobi=" << (jacobi.seconds / ourSeconds) << '\n';
        return 0;
    }

    double bestSeconds = std::numeric_limits<double>::infinity();
    std::size_t returned = 0;
    QualityMetrics metrics{};

    for (int repeat = 0; repeat < repeats; ++repeat) {
        if (check) {
            const auto start = Clock::now();
            gsb::EigenResult result;
            gsb::ErrorCode code = gsb::solveTridiagonal(d.data(), e.data(), n, options, result);
            const double seconds = elapsedSeconds(start, Clock::now());
            if (code != gsb::ErrorCode::Ok) {
                std::cerr << "solver failed: " << gsb::errorCodeName(code) << " " << result.message << '\n';
                return 1;
            }
            returned = result.count;
            metrics = measureResult(d, e, result);
            bestSeconds = std::min(bestSeconds, seconds);
        } else {
            DiscardSink sink;
            std::vector<double> eigenvalues;
            const auto start = Clock::now();
            gsb::ErrorCode code = gsb::solveTridiagonalStreaming(
                d.data(), e.data(), n, options, sink, &eigenvalues, nullptr);
            const double seconds = elapsedSeconds(start, Clock::now());
            if (code != gsb::ErrorCode::Ok) {
                std::cerr << "streaming solver failed: " << gsb::errorCodeName(code) << '\n';
                return 1;
            }
            returned = sink.calls;
            bestSeconds = std::min(bestSeconds, seconds);
        }
    }

    printJsonLine(caseName, n, returned, bestSeconds, peakRssMiB(),
                  check ? &metrics : nullptr);
    return 0;
}
