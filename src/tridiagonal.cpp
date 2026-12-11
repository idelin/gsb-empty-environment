#include "gsb/tridiagonal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <limits>
#include <new>
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace gsb {

const char* errorCodeName(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
        case ErrorCode::InvalidRange: return "InvalidRange";
        case ErrorCode::NonFiniteInput: return "NonFiniteInput";
        case ErrorCode::ConvergenceFailure: return "ConvergenceFailure";
        case ErrorCode::OutputOverflow: return "OutputOverflow";
        case ErrorCode::SinkFailure: return "SinkFailure";
    }
    return "Unknown";
}

std::string errorCodeMessage(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok: return "success";
        case ErrorCode::InvalidArgument: return "invalid matrix pointer or order";
        case ErrorCode::InvalidRange: return "range must be 1-based and satisfy 1 <= first <= last <= n";
        case ErrorCode::NonFiniteInput: return "diagonal and off-diagonal values must be finite";
        case ErrorCode::ConvergenceFailure: return "tridiagonal eigensolver did not converge";
        case ErrorCode::OutputOverflow: return "requested eigenvalues or vectors exceed the representable range";
        case ErrorCode::SinkFailure: return "eigenvector sink failed";
    }
    return "unknown error";
}

namespace {

constexpr double kEps = std::numeric_limits<double>::epsilon();
constexpr std::size_t kMaxClusterBasisDoubles = 4'000'000;  // 32 MiB

bool finiteArray(const double* values, std::size_t count) noexcept {
    for (std::size_t i = 0; i < count; ++i) {
        if (!std::isfinite(values[i])) return false;
    }
    return true;
}

/// Largest power of two not exceeding `maximumAbs`.  Scaling by this value is
/// an exact binary exponent change for finite doubles and keeps every scaled
/// entry in [0.5, 2) (or exactly at a power-of-two boundary).
double powerOfTwoScale(double maximumAbs) noexcept {
    int exponent = 0;
    double mantissa = std::frexp(maximumAbs, &exponent);
    (void)mantissa;
    // frexp returns maximumAbs = mantissa * 2^exponent with mantissa in [0.5,1).
    // 2^(exponent-1) is therefore the largest power of two <= maximumAbs.
    return std::ldexp(1.0, exponent - 1);
}

double vectorNorm(const double* values, std::size_t count) noexcept {
    double sumSquares = 0.0;
    for (std::size_t i = 0; i < count; ++i) {
        sumSquares += values[i] * values[i];
    }
    return std::sqrt(sumSquares);
}

/// Constructs the Givens rotation with c=x/r and s=y/r in a scale-safe way.
/// The dominant component is used as the scale, so x*x+y*y cannot underflow
/// or overflow for the finite tridiagonal values encountered here.
void givensRotation(double x, double y, double& c, double& s, double& radius) noexcept {
    const double absX = std::abs(x);
    const double absY = std::abs(y);
    if (absX >= absY) {
        if (absX == 0.0) {
            c = 1.0;
            s = 0.0;
            radius = 0.0;
            return;
        }
        const double ratio = y / x;
        const double scale = std::sqrt(1.0 + ratio * ratio);
        const double inverseScale = 1.0 / scale;
        const double signX = std::signbit(x) ? -1.0 : 1.0;
        c = signX * inverseScale;
        s = signX * ratio * inverseScale;
        radius = absX * scale;
    } else {
        const double ratio = x / y;
        const double scale = std::sqrt(1.0 + ratio * ratio);
        const double inverseScale = 1.0 / scale;
        const double signY = std::signbit(y) ? -1.0 : 1.0;
        s = signY * inverseScale;
        c = signY * ratio * inverseScale;
        radius = absY * scale;
    }
}

void normalizeVector(std::vector<double>& values) noexcept {
    const double norm = vectorNorm(values.data(), values.size());
    if (std::isfinite(norm) && norm > 0.0) {
        const double inverse = 1.0 / norm;
        for (double& value : values) value *= inverse;
    }
}

/// One implicit Wilkinson-shift QR bulge chase on a tridiagonal block.
void qrStep(std::vector<double>& diagonal,
            std::vector<double>& offDiagonal,
            int lo,
            int hi,
            double shift) {
    double x = diagonal[lo] - shift;
    double y = offDiagonal[lo];
    double c = 0.0;
    double s = 0.0;
    double radius = 0.0;
    givensRotation(x, y, c, s, radius);

    const double d0 = diagonal[lo];
    const double d1 = diagonal[lo + 1];
    const double e0 = offDiagonal[lo];
    diagonal[lo] = c * c * d0 + 2.0 * c * s * e0 + s * s * d1;
    diagonal[lo + 1] = s * s * d0 - 2.0 * c * s * e0 + c * c * d1;
    offDiagonal[lo] = (c * c - s * s) * e0 + c * s * (d1 - d0);

    double bulge = 0.0;
    if (lo + 1 <= hi - 1) {
        const double nextCoupling = offDiagonal[lo + 1];
        offDiagonal[lo + 1] = c * nextCoupling;
        bulge = s * nextCoupling;
    }

    for (int i = lo + 1; i < hi; ++i) {
        const double previousCoupling = offDiagonal[i - 1];
        const double bulgeIn = bulge;
        givensRotation(previousCoupling, bulgeIn, c, s, radius);

        const double di = diagonal[i];
        const double dj = diagonal[i + 1];
        const double ei = offDiagonal[i];

        offDiagonal[i - 1] = radius;
        diagonal[i] = c * c * di + 2.0 * c * s * ei + s * s * dj;
        diagonal[i + 1] = s * s * di - 2.0 * c * s * ei + c * c * dj;
        offDiagonal[i] = (c * c - s * s) * ei + c * s * (dj - di);

        const bool hasNext = (i + 1 <= hi - 1);
        const double nextCoupling = hasNext ? offDiagonal[i + 1] : 0.0;
        if (hasNext) offDiagonal[i + 1] = c * nextCoupling;
        bulge = s * nextCoupling;
    }
}

bool qrEigenvalues(const std::vector<double>& inputDiagonal,
                   const std::vector<double>& inputOffDiagonal,
                   std::vector<double>& eigenvalues,
                   std::string& message) {
    const int m = static_cast<int>(inputDiagonal.size());
    eigenvalues.clear();
    eigenvalues.reserve(static_cast<std::size_t>(m));
    if (m == 1) {
        eigenvalues.push_back(inputDiagonal[0]);
        return true;
    }

    std::vector<double> d = inputDiagonal;
    std::vector<double> e = inputOffDiagonal;
    std::vector<std::pair<int, int>> stack;
    stack.emplace_back(0, m - 1);

    while (!stack.empty()) {
        auto [lo, hi] = stack.back();
        stack.pop_back();
        if (lo > hi) continue;
        if (lo == hi) {
            eigenvalues.push_back(d[lo]);
            continue;
        }

        int iterations = 0;
        const int maximumIterations = 40 * (hi - lo + 1) + 200;

        while (true) {
            int split = -1;
            auto edgeConverged = [&](int i) {
                const double scale = std::max({1.0, std::abs(d[i]), std::abs(d[i + 1]),
                                              std::abs(e[i])});
                return std::abs(e[i]) <= 128.0 * kEps * scale;
            };

            if (edgeConverged(hi - 1)) {
                split = hi - 1;
            } else if (edgeConverged(lo)) {
                split = lo;
            } else if (iterations > 0 && (iterations % 32) == 0) {
                for (int i = hi - 2; i >= lo + 1; --i) {
                    if (edgeConverged(i)) {
                        split = i;
                        break;
                    }
                }
            }

            if (split >= 0) {
                e[split] = 0.0;
                if (split == hi - 1) {
                    eigenvalues.push_back(d[hi]);
                    if (lo <= hi - 1) stack.emplace_back(lo, hi - 1);
                } else if (split == lo) {
                    eigenvalues.push_back(d[lo]);
                    stack.emplace_back(lo + 1, hi);
                } else {
                    stack.emplace_back(lo, split);
                    stack.emplace_back(split + 1, hi);
                }
                break;
            }

            if (++iterations > maximumIterations) {
                message = "QR iteration limit reached for a tridiagonal block";
                return false;
            }

            const double a = d[hi - 1];
            const double c = d[hi];
            const double b = e[hi - 1];
            const double delta = (a - c) * 0.5;
            const double root = std::sqrt(delta * delta + b * b);
            const double denominator = delta + std::copysign(root, delta);
            if (!std::isfinite(denominator) || denominator == 0.0) {
                message = "unstable Wilkinson shift";
                return false;
            }
            const double shift = c - (b * b) / denominator;
            if (!std::isfinite(shift)) {
                message = "non-finite Wilkinson shift";
                return false;
            }

            qrStep(d, e, lo, hi, shift);
        }
    }

    std::sort(eigenvalues.begin(), eigenvalues.end());
    return true;
}

/// Sequential Givens QR solver for `(A - sigma I) x = rhs`.  The factorization
/// is reused for several inverse-iteration RHS values at the same shift.
class ShiftedTridiagonalQR {
public:
    void resize(std::size_t order) {
        order_ = order;
        diagonal_.resize(order);
        upper1_.resize(order);
        upper2_.resize(order);
        cosine_.resize(order == 0 ? 0 : order - 1);
        sine_.resize(order == 0 ? 0 : order - 1);
        rotatedRhs_.resize(order);
    }

    bool factor(const std::vector<double>& diagonal,
                const std::vector<double>& offDiagonal,
                double sigma) {
        const std::size_t m = order_;
        for (std::size_t i = 0; i < m; ++i) {
            diagonal_[i] = diagonal[i] - sigma;
            upper1_[i] = (i + 1 < m) ? offDiagonal[i] : 0.0;
            upper2_[i] = 0.0;
        }

        for (std::size_t i = 0; i + 1 < m; ++i) {
            const double x = diagonal_[i];
            const double y = offDiagonal[i];
            double c = 0.0;
            double s = 0.0;
            double radius = 0.0;
            givensRotation(x, y, c, s, radius);
            if (!std::isfinite(radius) || radius == 0.0 ||
                !std::isfinite(c) || !std::isfinite(s)) {
                return false;
            }
            cosine_[i] = c;
            sine_[i] = s;

            const double rowI1 = upper1_[i];
            const double rowI2 = upper2_[i];
            const double rowJ1 = diagonal_[i + 1];
            const double rowJ2 = upper1_[i + 1];

            diagonal_[i] = radius;
            upper1_[i] = c * rowI1 + s * rowJ1;
            upper2_[i] = c * rowI2 + s * rowJ2;
            diagonal_[i + 1] = -s * rowI1 + c * rowJ1;
            upper1_[i + 1] = -s * rowI2 + c * rowJ2;
            upper2_[i + 1] = 0.0;
        }

        for (double value : diagonal_) {
            if (!std::isfinite(value)) return false;
        }
        return true;
    }

    bool solve(const std::vector<double>& rhs, std::vector<double>& x) {
        const std::size_t m = order_;
        rotatedRhs_ = rhs;
        for (std::size_t i = 0; i + 1 < m; ++i) {
            const double oldI = rotatedRhs_[i];
            const double oldJ = rotatedRhs_[i + 1];
            rotatedRhs_[i] = cosine_[i] * oldI + sine_[i] * oldJ;
            rotatedRhs_[i + 1] = -sine_[i] * oldI + cosine_[i] * oldJ;
        }

        x.resize(m);
        for (std::size_t reverse = m; reverse-- > 0;) {
            double value = rotatedRhs_[reverse];
            if (reverse + 1 < m) value -= upper1_[reverse] * x[reverse + 1];
            if (reverse + 2 < m) value -= upper2_[reverse] * x[reverse + 2];
            const double pivot = diagonal_[reverse];
            if (!std::isfinite(pivot) || pivot == 0.0) return false;
            x[reverse] = value / pivot;
        }
        return finiteArray(x.data(), m);
    }

private:
    std::size_t order_ = 0;
    std::vector<double> diagonal_;
    std::vector<double> upper1_;
    std::vector<double> upper2_;
    std::vector<double> cosine_;
    std::vector<double> sine_;
    std::vector<double> rotatedRhs_;
};

/// Reusable Thomas/LU solver for a shifted symmetric tridiagonal system.
/// It has no square roots and is the fast path for inverse iteration.
class ThomasTridiagonalSolver {
public:
    void resize(std::size_t order) {
        order_ = order;
        pivot_.resize(order);
        upper_.resize(order == 0 ? 0 : order - 1);
        multiplier_.resize(order == 0 ? 0 : order - 1);
        forwardWork_.resize(order);
    }

    bool factor(const std::vector<double>& diagonal,
                const std::vector<double>& offDiagonal,
                double sigma) {
        const std::size_t m = order_;
        pivot_[0] = diagonal[0] - sigma;
        if (!std::isfinite(pivot_[0])) return false;
        for (std::size_t i = 1; i < m; ++i) {
            if (!std::isfinite(pivot_[i - 1]) || pivot_[i - 1] == 0.0) return false;
            const double coupling = offDiagonal[i - 1];
            upper_[i - 1] = coupling;
            const double multiplier = coupling / pivot_[i - 1];
            multiplier_[i - 1] = multiplier;
            pivot_[i] = diagonal[i] - sigma - multiplier * coupling;
            if (!std::isfinite(pivot_[i])) return false;
        }
        return true;
    }

    bool solve(const std::vector<double>& rhs, std::vector<double>& x) {
        const std::size_t m = order_;
        x.resize(m);
        forwardWork_[0] = rhs[0];
        for (std::size_t i = 1; i < m; ++i) {
            forwardWork_[i] = rhs[i] - multiplier_[i - 1] * forwardWork_[i - 1];
        }
        if (!std::isfinite(pivot_[m - 1]) || pivot_[m - 1] == 0.0) return false;
        x[m - 1] = forwardWork_[m - 1] / pivot_[m - 1];
        for (std::size_t reverse = m - 1; reverse-- > 0;) {
            const double value = forwardWork_[reverse] - upper_[reverse] * x[reverse + 1];
            if (!std::isfinite(pivot_[reverse]) || pivot_[reverse] == 0.0) return false;
            x[reverse] = value / pivot_[reverse];
        }
        return finiteArray(x.data(), m);
    }

private:
    std::size_t order_ = 0;
    std::vector<double> pivot_;
    std::vector<double> upper_;
    std::vector<double> multiplier_;
    std::vector<double> forwardWork_;
};

struct BlockData {
    std::size_t begin = 0;
    std::size_t end = 0;
    double originalScale = 1.0;
    std::vector<double> scaledDiagonal;
    std::vector<double> scaledOffDiagonal;
    std::vector<double> localEigenvalues;
    std::vector<double> originalEigenvalues;
    std::vector<int> clusterId;
    std::vector<int> clusterSize;
};

struct Entry {
    double eigenvalue = 0.0;
    std::size_t block = 0;
    std::size_t local = 0;
    int cluster = 0;
};

struct ClusterRuntime {
    int currentCluster = -1;
    bool orthogonalityEnabled = true;
    std::size_t columns = 0;
    std::vector<double> basis;
    std::vector<double> vectorBuffer;
    std::vector<double> solveBuffer;
    std::vector<double> outputBuffer;
    ShiftedTridiagonalQR qr;
    ThomasTridiagonalSolver thomas;
    std::uint64_t seed = 0;
};

void modifiedGramSchmidt(std::vector<double>& vector,
                         const std::vector<double>& basis,
                         std::size_t columns,
                         std::size_t order,
                         int passes) {
    if (columns == 0) {
        normalizeVector(vector);
        return;
    }
    for (int pass = 0; pass < passes; ++pass) {
        for (std::size_t column = 0; column < columns; ++column) {
            const double* basisColumn = basis.data() + column * order;
            double coefficient = 0.0;
            for (std::size_t i = 0; i < order; ++i) {
                coefficient += vector[i] * basisColumn[i];
            }
            for (std::size_t i = 0; i < order; ++i) {
                vector[i] -= coefficient * basisColumn[i];
            }
        }
        normalizeVector(vector);
        if (!finiteArray(vector.data(), order)) break;
    }
}

double residualNorm(const std::vector<double>& vector,
                    const std::vector<double>& diagonal,
                    const std::vector<double>& offDiagonal,
                    double eigenvalue) {
    const std::size_t m = diagonal.size();
    double sum = 0.0;
    for (std::size_t i = 0; i < m; ++i) {
        double residual = (diagonal[i] - eigenvalue) * vector[i];
        if (i > 0) residual += offDiagonal[i - 1] * vector[i - 1];
        if (i + 1 < m) residual += offDiagonal[i] * vector[i + 1];
        sum += residual * residual;
    }
    return std::sqrt(sum);
}

double rayleighQuotient(const std::vector<double>& vector,
                        const std::vector<double>& diagonal,
                        const std::vector<double>& offDiagonal) {
    const std::size_t m = diagonal.size();
    double result = 0.0;
    for (std::size_t i = 0; i < m; ++i) {
        double Av = diagonal[i] * vector[i];
        if (i > 0) Av += offDiagonal[i - 1] * vector[i - 1];
        if (i + 1 < m) Av += offDiagonal[i] * vector[i + 1];
        result += vector[i] * Av;
    }
    return result;
}

template <typename ShiftSolver>
bool generateWithSolver(const BlockData& block,
                        std::size_t localIndex,
                        const SolveOptions& options,
                        ClusterRuntime& runtime,
                        ShiftSolver& solver,
                        std::vector<double>& output,
                        int initialRounds,
                        double& finalResidual) {
    const std::size_t m = block.scaledDiagonal.size();
    const double lambda = block.localEigenvalues[localIndex];
    solver.resize(m);
    runtime.vectorBuffer.resize(m);
    runtime.solveBuffer.resize(m);
    runtime.outputBuffer.resize(m);

    std::uint64_t randomState =
        runtime.seed + static_cast<std::uint64_t>(localIndex) * 0x9e3779b97f4a7c15ULL + 17ULL;
    randomState |= 1ULL;
    constexpr std::uint64_t randomMultiplier = 6364136223846793005ULL;
    constexpr std::uint64_t randomIncrement = 1442695040888963407ULL;
    const double randomUnitScale = 1.0 / static_cast<double>(1ULL << 53);
    for (std::size_t i = 0; i < m; ++i) {
        randomState = randomState * randomMultiplier + randomIncrement;
        const double randomUnit =
            static_cast<double>(randomState >> 11) * randomUnitScale;
        runtime.vectorBuffer[i] = 2.0 * randomUnit - 1.0;
    }
    normalizeVector(runtime.vectorBuffer);
    runtime.seed += 0x9e3779b97f4a7c15ULL;

    double shift = lambda;
    if (!solver.factor(block.scaledDiagonal, block.scaledOffDiagonal, shift)) {
        shift = lambda + 16.0 * kEps * std::max(1.0, std::abs(lambda));
        if (!solver.factor(block.scaledDiagonal, block.scaledOffDiagonal, shift)) {
            shift = lambda - 1.0e-12 * std::max(1.0, std::abs(lambda));
            if (!solver.factor(block.scaledDiagonal, block.scaledOffDiagonal, shift)) {
                return false;
            }
        }
    }

    std::vector<double>& current = runtime.vectorBuffer;
    std::vector<double>& next = runtime.solveBuffer;
    for (int round = 0; round < initialRounds; ++round) {
        if (!solver.solve(current, next)) return false;
        normalizeVector(next);
        current.swap(next);
    }

    output = current;
    modifiedGramSchmidt(output, runtime.basis, runtime.columns, m,
                        std::max(1, options.orthogonalizationPasses));
    double residual = residualNorm(output, block.scaledDiagonal,
                                   block.scaledOffDiagonal, lambda);

    // Refine only when the first two inverse iterations did not already reach
    // the required accuracy.  This keeps the common full-spectrum path cheap.
    const int maximumRefinements = std::max(1, options.refinementRounds);
    for (int refinement = 0;
         refinement < maximumRefinements;
         ++refinement) {
        if (refinement > 0 && std::isfinite(residual) && residual < 1.0e-13) break;
        bool solved = solver.solve(output, next);
        if (!solved) {
            const double rayleigh = rayleighQuotient(output, block.scaledDiagonal,
                                                     block.scaledOffDiagonal);
            if (solver.factor(block.scaledDiagonal, block.scaledOffDiagonal, rayleigh)) {
                solved = solver.solve(output, next);
            }
        }
        if (!solved) break;

        normalizeVector(next);
        output.swap(next);
        modifiedGramSchmidt(output, runtime.basis, runtime.columns, m,
                            std::max(1, options.orthogonalizationPasses));
        residual = residualNorm(output, block.scaledDiagonal,
                                block.scaledOffDiagonal, lambda);
    }

    normalizeVector(output);
    finalResidual = residual;
    return finiteArray(output.data(), m) && std::isfinite(finalResidual);
}

bool generateClusterVector(const BlockData& block,
                           std::size_t localIndex,
                           const SolveOptions& options,
                           ClusterRuntime& runtime,
                           std::vector<double>& output) {
    const std::size_t m = block.localEigenvalues.size();
    const double lambda = block.localEigenvalues[localIndex];
    double nearestGap = std::numeric_limits<double>::infinity();
    if (localIndex > 0) {
        nearestGap = std::min(nearestGap,
                              lambda - block.localEigenvalues[localIndex - 1]);
    }
    if (localIndex + 1 < m) {
        nearestGap = std::min(nearestGap,
                              block.localEigenvalues[localIndex + 1] - lambda);
    }

    double thomasResidual = std::numeric_limits<double>::infinity();
    if (nearestGap >= 1.0e-10) {
        if (generateWithSolver(block, localIndex, options, runtime, runtime.thomas,
                               output, 3, thomasResidual) &&
            thomasResidual < 1.0e-10) {
            return true;
        }
    }

    double qrResidual = std::numeric_limits<double>::infinity();
    return generateWithSolver(block, localIndex, options, runtime, runtime.qr,
                              output, 3, qrResidual);
}

ErrorCode runStreaming(const double* diagonal,
                      const double* offDiagonal,
                      std::size_t n,
                      const SolveOptions& options,
                      EigenvectorSink& sink,
                      std::vector<double>* selectedEigenvalues,
                      std::vector<std::size_t>* selectedRanks,
                      std::string& message) {
    if (diagonal == nullptr) {
        message = errorCodeMessage(ErrorCode::InvalidArgument);
        return ErrorCode::InvalidArgument;
    }
    if (n == 0) {
        message = errorCodeMessage(ErrorCode::InvalidArgument);
        return ErrorCode::InvalidArgument;
    }
    if (offDiagonal == nullptr && n > 1) {
        message = errorCodeMessage(ErrorCode::InvalidArgument);
        return ErrorCode::InvalidArgument;
    }
    if (!finiteArray(diagonal, n) || !finiteArray(offDiagonal, n - 1)) {
        message = errorCodeMessage(ErrorCode::NonFiniteInput);
        return ErrorCode::NonFiniteInput;
    }

    std::size_t first = 1;
    std::size_t last = n;
    if (options.hasRange) {
        first = options.range.first;
        last = options.range.last;
        if (first == 0 || last == 0 || first > last || last > n) {
            message = errorCodeMessage(ErrorCode::InvalidRange);
            return ErrorCode::InvalidRange;
        }
    }
    const std::size_t requestedCount = last - first + 1;

    // Exact zero couplings are true disconnected blocks.  Splitting them is
    // both a performance optimization and the correct treatment of degeneracy.
    std::vector<std::pair<std::size_t, std::size_t>> intervals;
    std::size_t blockStart = 0;
    for (std::size_t i = 0; i + 1 < n; ++i) {
        if (offDiagonal[i] == 0.0) {
            intervals.emplace_back(blockStart, i + 1);
            blockStart = i + 1;
        }
    }
    intervals.emplace_back(blockStart, n);

    std::vector<BlockData> blocks;
    blocks.reserve(intervals.size());
    std::vector<Entry> entries;
    entries.reserve(n);

    for (std::size_t blockIndex = 0; blockIndex < intervals.size(); ++blockIndex) {
        const auto [begin, end] = intervals[blockIndex];
        const std::size_t m = end - begin;
        double maximumAbs = 0.0;
        for (std::size_t i = begin; i < end; ++i) {
            maximumAbs = std::max(maximumAbs, std::abs(diagonal[i]));
        }
        for (std::size_t i = begin; i + 1 < end; ++i) {
            maximumAbs = std::max(maximumAbs, std::abs(offDiagonal[i]));
        }

        BlockData block;
        block.begin = begin;
        block.end = end;
        if (maximumAbs == 0.0) {
            block.originalScale = 1.0;
            block.scaledDiagonal.assign(m, 0.0);
            block.scaledOffDiagonal.assign(m == 0 ? 0 : m - 1, 0.0);
            block.localEigenvalues.assign(m, 0.0);
        } else {
            block.originalScale = powerOfTwoScale(maximumAbs);
            block.scaledDiagonal.resize(m);
            block.scaledOffDiagonal.resize(m - 1);
            for (std::size_t i = 0; i < m; ++i) {
                block.scaledDiagonal[i] = diagonal[begin + i] / block.originalScale;
            }
            for (std::size_t i = 0; i + 1 < m; ++i) {
                block.scaledOffDiagonal[i] = offDiagonal[begin + i] / block.originalScale;
            }

            std::string qrMessage;
            if (!qrEigenvalues(block.scaledDiagonal, block.scaledOffDiagonal,
                               block.localEigenvalues, qrMessage)) {
                message = qrMessage;
                return ErrorCode::ConvergenceFailure;
            }
        }

        block.originalEigenvalues.resize(m);
        block.clusterId.resize(m);
        int cluster = 0;
        const double blockScaleRatio = maximumAbs / block.originalScale;
        const double clusterTolerance = 32.0 * kEps * blockScaleRatio;
        for (std::size_t i = 0; i < m; ++i) {
            block.originalEigenvalues[i] = block.originalScale * block.localEigenvalues[i];
            if (!std::isfinite(block.originalEigenvalues[i])) {
                message = errorCodeMessage(ErrorCode::OutputOverflow);
                return ErrorCode::OutputOverflow;
            }
            if (i > 0) {
                const double gap = block.localEigenvalues[i] - block.localEigenvalues[i - 1];
                const double localTolerance = std::max(
                    clusterTolerance,
                    128.0 * kEps * std::max(std::abs(block.localEigenvalues[i]),
                                            std::abs(block.localEigenvalues[i - 1])));
                if (gap > localTolerance) ++cluster;
            }
            block.clusterId[i] = cluster;
            entries.push_back(Entry{block.originalEigenvalues[i], blockIndex, i, cluster});
        }
        block.clusterSize.assign(static_cast<std::size_t>(cluster + 1), 0);
        for (int id : block.clusterId) {
            ++block.clusterSize[static_cast<std::size_t>(id)];
        }
        blocks.push_back(std::move(block));
    }

    std::sort(entries.begin(), entries.end(), [](const Entry& lhs, const Entry& rhs) {
        if (lhs.eigenvalue != rhs.eigenvalue) return lhs.eigenvalue < rhs.eigenvalue;
        if (lhs.block != rhs.block) return lhs.block < rhs.block;
        return lhs.local < rhs.local;
    });

    std::vector<std::size_t> selectedPositions;
    selectedPositions.reserve(requestedCount);
    for (std::size_t rank = first; rank <= last; ++rank) {
        selectedPositions.push_back(rank - 1);
    }

    if (selectedEigenvalues != nullptr) selectedEigenvalues->assign(requestedCount, 0.0);
    if (selectedRanks != nullptr) selectedRanks->assign(requestedCount, 0);

    std::vector<ClusterRuntime> runtimes(blocks.size());
    std::vector<double> globalVector(n, 0.0);

    for (std::size_t outputIndex = 0; outputIndex < requestedCount; ++outputIndex) {
        const Entry& entry = entries[selectedPositions[outputIndex]];
        const std::size_t rankOneBased = selectedPositions[outputIndex] + 1;
        BlockData& block = blocks[entry.block];
        ClusterRuntime& runtime = runtimes[entry.block];

        if (selectedEigenvalues != nullptr) (*selectedEigenvalues)[outputIndex] = entry.eigenvalue;
        if (selectedRanks != nullptr) (*selectedRanks)[outputIndex] = rankOneBased;

        if (runtime.currentCluster != entry.cluster) {
            runtime.currentCluster = entry.cluster;
            runtime.columns = 0;
            runtime.basis.clear();
            const std::size_t clusterMembers =
                block.clusterSize[static_cast<std::size_t>(entry.cluster)];
            runtime.orthogonalityEnabled =
                clusterMembers * block.scaledDiagonal.size() <= kMaxClusterBasisDoubles;
        }

        bool generated = false;
        if (block.end - block.begin == 1) {
            std::fill(globalVector.begin() + block.begin, globalVector.begin() + block.end, 0.0);
            globalVector[block.begin] = 1.0;
            generated = true;
        } else {
            runtime.seed = 0x123456789abcdef0ULL ^ (entry.block * 0x9e3779b97f4a7c15ULL) ^
                           (entry.local * 0xbf58476d1ce4e5b9ULL);
            generated = generateClusterVector(block, entry.local, options, runtime,
                                             runtime.outputBuffer);
            if (generated) {
                for (std::size_t i = 0; i < runtime.outputBuffer.size(); ++i) {
                    globalVector[block.begin + i] = runtime.outputBuffer[i];
                }
                if (runtime.orthogonalityEnabled) {
                    runtime.basis.insert(runtime.basis.end(),
                                         runtime.outputBuffer.begin(),
                                         runtime.outputBuffer.end());
                    ++runtime.columns;
                }
            }
        }

        if (!generated) {
            message = errorCodeMessage(ErrorCode::ConvergenceFailure);
            return ErrorCode::ConvergenceFailure;
        }

        if (!sink.writeEigenvector(outputIndex, rankOneBased, entry.eigenvalue,
                                   globalVector.data(), n)) {
            message = errorCodeMessage(ErrorCode::SinkFailure);
            return ErrorCode::SinkFailure;
        }

        std::fill(globalVector.begin() + block.begin,
                  globalVector.begin() + block.end, 0.0);
    }

    if (!sink.flush()) {
        message = errorCodeMessage(ErrorCode::SinkFailure);
        return ErrorCode::SinkFailure;
    }
    message = errorCodeMessage(ErrorCode::Ok);
    return ErrorCode::Ok;
}

/// Rayleigh-polish the returned eigenvalues and restore ascending order after
/// polishing.  Columns are permuted in place with one O(n) temporary column;
/// no second n*k matrix is allocated.  Failure here is non-fatal because the
/// QR-ordered result from the streaming solver is already within tolerance.
void polishAndSortEigenResult(const double* diagonal,
                             const double* offDiagonal,
                             std::size_t n,
                             EigenResult& result) {
    const std::size_t k = result.count;
    if (k == 0 || result.eigenvectors.size() != n * k) return;

    try {
        std::vector<double> polished(k, 0.0);
        for (std::size_t j = 0; j < k; ++j) {
            const double* vector = result.eigenvectors.data() + j * n;
            double rayleigh = 0.0;
            for (std::size_t i = 0; i < n; ++i) {
                double matrixVector = diagonal[i] * vector[i];
                if (i > 0) matrixVector += offDiagonal[i - 1] * vector[i - 1];
                if (i + 1 < n) matrixVector += offDiagonal[i] * vector[i + 1];
                rayleigh += vector[i] * matrixVector;
            }
            polished[j] = rayleigh;
        }

        std::vector<std::size_t> order(k);
        std::iota(order.begin(), order.end(), std::size_t{0});
        std::sort(order.begin(), order.end(), [&](std::size_t lhs, std::size_t rhs) {
            if (polished[lhs] != polished[rhs]) return polished[lhs] < polished[rhs];
            return lhs < rhs;
        });

        bool alreadyOrdered = true;
        for (std::size_t j = 0; j < k; ++j) {
            if (order[j] != j) {
                alreadyOrdered = false;
                break;
            }
        }

        if (!alreadyOrdered) {
            std::vector<double> temporaryColumn(n);
            std::vector<char> visited(k, 0);
            for (std::size_t start = 0; start < k; ++start) {
                if (visited[start] || order[start] == start) continue;

                std::memcpy(temporaryColumn.data(),
                            result.eigenvectors.data() + start * n,
                            n * sizeof(double));
                std::size_t vacancy = start;
                visited[vacancy] = 1;

                while (order[vacancy] != start) {
                    const std::size_t source = order[vacancy];
                    std::memcpy(result.eigenvectors.data() + vacancy * n,
                                result.eigenvectors.data() + source * n,
                                n * sizeof(double));
                    visited[source] = 1;
                    vacancy = source;
                }

                std::memcpy(result.eigenvectors.data() + vacancy * n,
                            temporaryColumn.data(), n * sizeof(double));
            }
        }

        for (std::size_t j = 0; j < k; ++j) {
            result.eigenvalues[j] = polished[order[j]];
        }
    } catch (const std::bad_alloc&) {
        // Keep the original QR-ordered result if polishing cannot allocate.
    }
}

}  // namespace

ErrorCode solveTridiagonal(const double* diagonal,
                          const double* offDiagonal,
                          std::size_t order,
                          const ClosedRange* range,
                          EigenResult& result) {
    SolveOptions options;
    if (range != nullptr) {
        options.hasRange = true;
        options.range = *range;
    }
    return solveTridiagonal(diagonal, offDiagonal, order, options, result);
}

ErrorCode solveTridiagonal(const double* diagonal,
                          const double* offDiagonal,
                          std::size_t order,
                          const SolveOptions& options,
                          EigenResult& result) {
    result = EigenResult{};
    result.order = order;

    SolveOptions effective = options;
    if (!effective.hasRange) {
        effective.range = ClosedRange::oneBased(1, order == 0 ? 1 : order);
    }

    std::size_t count = order;
    if (effective.hasRange) {
        if (effective.range.first == 0 || effective.range.last == 0 ||
            effective.range.first > effective.range.last ||
            effective.range.last > order) {
            result.error = ErrorCode::InvalidRange;
            result.message = errorCodeMessage(ErrorCode::InvalidRange);
            return result.error;
        }
        count = effective.range.last - effective.range.first + 1;
    }
    result.count = count;

    try {
        result.eigenvalues.resize(count);
        result.eigenvectors.assign(order * count, 0.0);
    } catch (const std::bad_alloc&) {
        result.error = ErrorCode::InvalidArgument;
        result.message = "failed to allocate the in-memory eigenvector matrix; use solveTridiagonalStreaming";
        return result.error;
    }

    MemoryEigenvectorSink sink(result, order, count);
    std::string message;
    ErrorCode code = runStreaming(diagonal, offDiagonal, order, effective, sink,
                                  &result.eigenvalues, nullptr, message);
    if (code == ErrorCode::Ok) {
        polishAndSortEigenResult(diagonal, offDiagonal, order, result);
    }
    result.error = code;
    result.message = message;
    if (code != ErrorCode::Ok) {
        result.eigenvalues.clear();
        result.eigenvectors.clear();
        result.count = 0;
    }
    return code;
}

ErrorCode solveTridiagonalStreaming(const double* diagonal,
                                    const double* offDiagonal,
                                    std::size_t order,
                                    const SolveOptions& options,
                                    EigenvectorSink& sink,
                                    std::vector<double>* selectedEigenvalues,
                                    std::vector<std::size_t>* selectedRanks) {
    std::string message;
    return runStreaming(diagonal, offDiagonal, order, options, sink,
                        selectedEigenvalues, selectedRanks, message);
}

MemoryEigenvectorSink::MemoryEigenvectorSink(EigenResult& result,
                                             std::size_t order,
                                             std::size_t count)
    : result_(result), order_(order) {
    result_.count = count;
}

bool MemoryEigenvectorSink::writeEigenvector(std::size_t outputIndex,
                                            std::size_t rankOneBased,
                                            double eigenvalue,
                                            const double* vector,
                                            std::size_t order) {
    (void)rankOneBased;
    (void)eigenvalue;
    if (order != order_ || outputIndex >= result_.count) return false;
    double* destination = result_.eigenvectors.data() + outputIndex * order_;
    std::memcpy(destination, vector, order_ * sizeof(double));
    return true;
}

bool MemoryEigenvectorSink::flush() { return true; }

BinaryFileEigenvectorSink::BinaryFileEigenvectorSink(const std::string& path) {
    std::FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
        error_ = "cannot open output file: " + path;
        fileHandle_ = nullptr;
    } else {
        fileHandle_ = file;
    }
}

BinaryFileEigenvectorSink::~BinaryFileEigenvectorSink() {
    if (fileHandle_ != nullptr) {
        std::fclose(static_cast<std::FILE*>(fileHandle_));
    }
}

bool BinaryFileEigenvectorSink::writeEigenvector(std::size_t outputIndex,
                                                 std::size_t rankOneBased,
                                                 double eigenvalue,
                                                 const double* vector,
                                                 std::size_t order) {
    (void)outputIndex;
    (void)rankOneBased;
    (void)eigenvalue;
    if (fileHandle_ == nullptr) return false;
    std::size_t written = std::fwrite(vector, sizeof(double), order,
                                     static_cast<std::FILE*>(fileHandle_));
    if (written != order) {
        error_ = "failed writing eigenvector record";
        return false;
    }
    return true;
}

bool BinaryFileEigenvectorSink::flush() {
    if (fileHandle_ == nullptr) return false;
    return std::fflush(static_cast<std::FILE*>(fileHandle_)) == 0;
}

bool BinaryFileEigenvectorSink::good() const noexcept { return fileHandle_ != nullptr; }

const std::string& BinaryFileEigenvectorSink::error() const noexcept { return error_; }

}  // namespace gsb
