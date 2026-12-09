#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(NNCP_HAVE_CBLAS)
#include <cblas.h>
#define NNCP_CBLAS_AVAILABLE 1
#elif defined(__APPLE__) && !defined(NNCP_NO_ACCELERATE)
#include <Accelerate/Accelerate.h>
#define NNCP_CBLAS_AVAILABLE 1
#endif

namespace nncp {

inline constexpr int kDefaultRank = 32;
inline constexpr double kDefaultTolerance = 1.0e-3;
inline constexpr int kDefaultMaxIterations = 128;

class Error : public std::runtime_error {
public:
    explicit Error(const std::string& message) : std::runtime_error(message) {}
};

class InvalidArgumentError : public Error {
public:
    explicit InvalidArgumentError(const std::string& message) : Error(message) {}
};

class InputTensorError : public Error {
public:
    explicit InputTensorError(const std::string& message) : Error(message) {}
};

class NumericalError : public Error {
public:
    explicit NumericalError(const std::string& message) : Error(message) {}
};

// Tensor layout: C-order double array X[i*d1*d2 + j*d2 + k].
// Factor matrices are row-major and component-major in columns:
// A[i*rank+r], B[j*rank+r], C[k*rank+r].
struct Options {
    int rank = kDefaultRank;
    double relative_tolerance = kDefaultTolerance;
    int max_iterations = kDefaultMaxIterations;
    std::uint64_t seed = 0x123456789abcdef0ULL;
    int threads = 1;  // The solver itself is strictly serial.
    int inner_passes = 8;
    bool balance_column_scales = true;
    bool verbose = false;
    int stagnation_patience = 24;
    double stagnation_relative_improvement = 1.0e-12;
};

struct Factors {
    int dim0 = 0;
    int dim1 = 0;
    int dim2 = 0;
    int rank = 0;
    std::vector<double> mode0;
    std::vector<double> mode1;
    std::vector<double> mode2;

    bool valid() const {
        return dim0 > 0 && dim1 > 0 && dim2 > 0 && rank > 0 &&
               mode0.size() == static_cast<std::size_t>(dim0) * rank &&
               mode1.size() == static_cast<std::size_t>(dim1) * rank &&
               mode2.size() == static_cast<std::size_t>(dim2) * rank;
    }
};

struct Report {
    double initial_relative_error = std::numeric_limits<double>::quiet_NaN();
    double relative_error = std::numeric_limits<double>::quiet_NaN();
    double tolerance = 0.0;
    int iterations = 0;
    int max_iterations = 0;
    int rank = 0;
    std::uint64_t seed = 0;
    bool converged = false;
    bool reached_iteration_limit = false;
    bool stagnated = false;
    bool all_zero_tensor = false;
    double elapsed_ms = 0.0;
    std::size_t tensor_elements = 0;
    std::size_t workspace_bytes = 0;
    std::string backend = "portable-scalar";
    std::string message;
};

struct Result {
    Factors factors;
    Report report;
};

namespace detail {

using Clock = std::chrono::steady_clock;

inline double elapsed_ms(Clock::time_point start, Clock::time_point finish) {
    return std::chrono::duration<double, std::milli>(finish - start).count();
}

inline void require_shape(int dim0, int dim1, int dim2, int rank) {
    if (dim0 <= 0 || dim1 <= 0 || dim2 <= 0) {
        throw InvalidArgumentError(
            "tensor dimensions must be positive; got " + std::to_string(dim0) + "x" +
            std::to_string(dim1) + "x" + std::to_string(dim2));
    }
    if (rank <= 0) {
        throw InvalidArgumentError("rank must be positive; got " + std::to_string(rank));
    }
    const std::size_t d0 = static_cast<std::size_t>(dim0);
    const std::size_t d1 = static_cast<std::size_t>(dim1);
    const std::size_t d2 = static_cast<std::size_t>(dim2);
    const std::size_t r = static_cast<std::size_t>(rank);
    if (d0 > std::numeric_limits<std::size_t>::max() / d1 ||
        d0 * d1 > std::numeric_limits<std::size_t>::max() / d2 ||
        d0 * d1 * d2 > std::numeric_limits<std::size_t>::max() / r ||
        d1 * d2 > std::numeric_limits<std::size_t>::max() / r) {
        throw InvalidArgumentError("dimension/rank product overflows size_t");
    }
}

inline void validate_options(const Options& options) {
    if (!std::isfinite(options.relative_tolerance) || options.relative_tolerance < 0.0) {
        throw InvalidArgumentError("relative_tolerance must be finite and non-negative");
    }
    if (options.max_iterations <= 0) {
        throw InvalidArgumentError("max_iterations must be positive");
    }
    if (options.threads != 1) {
        throw InvalidArgumentError("This deterministic build supports threads=1 only");
    }
    if (options.inner_passes < 1 || options.inner_passes > 256) {
        throw InvalidArgumentError("inner_passes must be in [1, 256]");
    }
    if (options.stagnation_patience < 1) {
        throw InvalidArgumentError("stagnation_patience must be positive");
    }
    if (!std::isfinite(options.stagnation_relative_improvement) ||
        options.stagnation_relative_improvement < 0.0) {
        throw InvalidArgumentError("stagnation_relative_improvement must be finite and non-negative");
    }
}

struct TensorStats {
    double scale = 0.0;
    double normalized_norm_squared = 0.0;
    long double raw_norm_squared = 0.0L;
    double raw_norm_squared_double = 0.0;
};

inline TensorStats inspect_tensor(const double* tensor, std::size_t count) {
    if (tensor == nullptr) {
        throw InvalidArgumentError("tensor pointer is null");
    }
    TensorStats stats;
    double sum_squares = 0.0;
    double max_abs = 0.0;
    for (std::size_t index = 0; index < count; ++index) {
        const double value = tensor[index];
        if (!std::isfinite(value)) {
            throw InputTensorError("tensor contains a non-finite element at index " +
                                   std::to_string(index));
        }
        if (value < 0.0) {
            throw InputTensorError("tensor contains a negative element at index " +
                                   std::to_string(index));
        }
        max_abs = std::max(max_abs, value);
        sum_squares += value * value;
    }
    stats.raw_norm_squared_double = sum_squares;
    stats.raw_norm_squared = static_cast<long double>(sum_squares);
    if (max_abs == 0.0) {
        return stats;
    }

    double scale = max_abs;
    if (std::isfinite(sum_squares) && sum_squares > 0.0) {
        const double frobenius = std::sqrt(sum_squares);
        if (std::isfinite(frobenius) && frobenius > 0.0) scale = frobenius;
    } else {
        long double robust_sum = 0.0L;
        for (std::size_t index = 0; index < count; ++index) {
            const double value = tensor[index];
            robust_sum += static_cast<long double>(value) * value;
        }
        stats.raw_norm_squared = robust_sum;
        const long double frobenius = sqrtl(robust_sum);
        if (frobenius <= static_cast<long double>(std::numeric_limits<double>::max())) {
            scale = static_cast<double>(frobenius);
        }
    }
    if (!std::isfinite(scale) || scale <= 0.0) scale = max_abs;
    stats.scale = scale;
    stats.normalized_norm_squared =
        sum_squares / (scale * scale);
    if (!std::isfinite(stats.normalized_norm_squared) ||
        stats.normalized_norm_squared <= 0.0) {
        stats.normalized_norm_squared = static_cast<double>(
            stats.raw_norm_squared /
            (static_cast<long double>(max_abs) * max_abs));
    }
    return stats;
}

class DeterministicRng {
public:
    explicit DeterministicRng(std::uint64_t seed)
        : state_(seed + 0x9e3779b97f4a7c15ULL) {
        for (int warm = 0; warm < 4; ++warm) next_u64();
    }

    std::uint64_t next_u64() {
        std::uint64_t z = (state_ += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }

    double uniform01() {
        return static_cast<double>(next_u64() >> 11) *
               (1.0 / static_cast<double>(1ULL << 53));
    }

    double positive_value() {
        return 0.03 + 0.94 * uniform01();
    }

private:
    std::uint64_t state_;
};

inline void configure_serial_backend() {
#if defined(__APPLE__) && defined(BLAS_THREADING_SINGLE_THREADED)
    BLASSetThreading(BLAS_THREADING_SINGLE_THREADED);
#endif
    setenv("VECLIB_MAXIMUM_THREADS", "1", 1);
    setenv("OPENBLAS_NUM_THREADS", "1", 1);
    setenv("OMP_NUM_THREADS", "1", 1);
}

inline void gemm_row_major(bool transpose_a, bool transpose_b, int m, int n, int k,
                           double alpha, const double* a, int lda,
                           const double* b, int ldb, double beta,
                           double* c, int ldc) {
#if defined(NNCP_CBLAS_AVAILABLE)
    cblas_dgemm(CblasRowMajor,
                transpose_a ? CblasTrans : CblasNoTrans,
                transpose_b ? CblasTrans : CblasNoTrans,
                m, n, k, alpha, a, lda, b, ldb, beta, c, ldc);
#else
    for (int i = 0; i < m; ++i) {
        for (int j = 0; j < n; ++j) {
            double sum = beta * c[static_cast<std::size_t>(i) * ldc + j];
            for (int p = 0; p < k; ++p) {
                const double av = transpose_a
                    ? a[static_cast<std::size_t>(p) * lda + i]
                    : a[static_cast<std::size_t>(i) * lda + p];
                const double bv = transpose_b
                    ? b[static_cast<std::size_t>(j) * ldb + p]
                    : b[static_cast<std::size_t>(p) * ldb + j];
                sum += alpha * av * bv;
            }
            c[static_cast<std::size_t>(i) * ldc + j] = sum;
        }
    }
#endif
}

inline void gram_transpose_times_self(const double* matrix, int rows, int rank,
                                     double* gram) {
    gemm_row_major(true, false, rank, rank, rows, 1.0, matrix, rank,
                   matrix, rank, 0.0, gram, rank);
}

inline void hadamard_product(const double* left, const double* right, int rank,
                             double* output) {
    const int count = rank * rank;
    for (int index = 0; index < count; ++index) {
        output[index] = left[index] * right[index];
    }
}

// One or more cyclic HALS coordinate sweeps for one factor matrix.
// H = X_(mode) * Khatri-Rao(other modes), G = KRP^T KRP.
inline void hals_update(double* factor, int rows, int rank,
                        const double* h, const double* gram, int passes) {
    std::vector<double> gram_column(rank);
    for (int pass = 0; pass < std::max(1, passes); ++pass) {
        for (int component = 0; component < rank; ++component) {
            for (int other = 0; other < rank; ++other) {
                gram_column[other] =
                    gram[static_cast<std::size_t>(other) * rank + component];
            }
            const double denominator = gram_column[component];
            if (!std::isfinite(denominator) || denominator <= 1.0e-300) continue;

            for (int row = 0; row < rows; ++row) {
                double numerator =
                    h[static_cast<std::size_t>(row) * rank + component];
                double* factor_row = factor + static_cast<std::size_t>(row) * rank;
                for (int other = 0; other < rank; ++other) {
                    numerator -= factor_row[other] * gram_column[other];
                }
                double updated = factor_row[component] + numerator / denominator;
                if (!std::isfinite(updated) || updated < 0.0) updated = 0.0;
                factor_row[component] = updated;
            }
        }
    }
}

inline double model_norm_squared(const double* ata, const double* btb,
                                 const double* ctc, int rank) {
    long double total = 0.0L;
    for (int r = 0; r < rank; ++r) {
        for (int s = 0; s < rank; ++s) {
            const int index = r * rank + s;
            total += static_cast<long double>(ata[index]) * btb[index] * ctc[index];
        }
    }
    return static_cast<double>(total);
}

// HC[k,r] = sum_{i,j} X[i,j,k] A[i,r] B[j,r].
inline void mode2_mttkrp(const double* tensor, int d0, int d1, int d2, int rank,
                         const double* a, const double* b, double alpha,
                         double* hc, double* work_d1_rank) {
    std::fill(hc, hc + static_cast<std::size_t>(d2) * rank, 0.0);
    for (int i = 0; i < d0; ++i) {
        const double* ai = a + static_cast<std::size_t>(i) * rank;
        for (int j = 0; j < d1; ++j) {
            const double* bj = b + static_cast<std::size_t>(j) * rank;
            double* wj = work_d1_rank + static_cast<std::size_t>(j) * rank;
            for (int r = 0; r < rank; ++r) wj[r] = ai[r] * bj[r];
        }
        const double* slab = tensor + static_cast<std::size_t>(i) * d1 * d2;
        gemm_row_major(true, false, d2, rank, d1, alpha, slab, d2,
                       work_d1_rank, rank, 1.0, hc, rank);
    }
}

class CpSolver {
public:
    CpSolver(const double* tensor, int d0, int d1, int d2, const Options& options,
             const TensorStats& stats)
        : tensor_(tensor), d0_(d0), d1_(d1), d2_(d2), rank_(options.rank),
          options_(options), stats_(stats), inv_scale_(1.0 / stats.scale) {
        a_.assign(static_cast<std::size_t>(d0) * rank_, 0.0);
        b_.assign(static_cast<std::size_t>(d1) * rank_, 0.0);
        c_.assign(static_cast<std::size_t>(d2) * rank_, 0.0);
        ha_.assign(static_cast<std::size_t>(d0) * rank_, 0.0);
        hb_.assign(static_cast<std::size_t>(d1) * rank_, 0.0);
        hc_.assign(static_cast<std::size_t>(d2) * rank_, 0.0);
        p_bc_.assign(static_cast<std::size_t>(d1) * d2 * rank_, 0.0);
        scaled_c_.assign(static_cast<std::size_t>(d2) * rank_, 0.0);
        work_b_.assign(static_cast<std::size_t>(d1) * rank_, 0.0);
        gram_.assign(rank_ * rank_, 0.0);
        ata_.assign(rank_ * rank_, 0.0);
        btb_.assign(rank_ * rank_, 0.0);
        ctc_.assign(rank_ * rank_, 0.0);
        workspace_bytes_ =
            (a_.size() + b_.size() + c_.size() + ha_.size() + hb_.size() +
             hc_.size() + p_bc_.size() + scaled_c_.size() + work_b_.size() +
             gram_.size() + ata_.size() + btb_.size() + ctc_.size()) * sizeof(double);
    }

    Result run() {
        if (stats_.scale == 0.0) return zero_result();

        const auto start = Clock::now();
        initialize_factors();
        refresh_grams();
        double previous_error = error_from_state(true);

        Report report;
        report.initial_relative_error = previous_error;
        report.relative_error = previous_error;
        report.tolerance = options_.relative_tolerance;
        report.max_iterations = options_.max_iterations;
        report.rank = rank_;
        report.seed = options_.seed;
        report.tensor_elements = static_cast<std::size_t>(d0_) * d1_ * d2_;
        report.workspace_bytes = workspace_bytes_;
        report.backend = backend_name();

        int stagnant_rounds = 0;
        for (int iteration = 1; iteration <= options_.max_iterations; ++iteration) {
            update_mode_a();
            update_mode_b();
            update_mode_c();

            const double error = error_from_state(false);
            report.iterations = iteration;
            report.relative_error = error;
            if (!std::isfinite(error)) {
                throw NumericalError("non-finite reconstruction error after iteration " +
                                     std::to_string(iteration));
            }
            if (options_.verbose) {
                std::fprintf(stderr, "[nncp] iter=%d rel=%.12g\n", iteration, error);
            }
            if (error <= options_.relative_tolerance) {
                report.converged = true;
                report.message = "relative error reached tolerance";
                break;
            }

            const double improvement = previous_error - error;
            const double improvement_scale = std::max(1.0, std::abs(previous_error));
            if (improvement < options_.stagnation_relative_improvement * improvement_scale) {
                ++stagnant_rounds;
            } else {
                stagnant_rounds = 0;
            }
            previous_error = error;

            if (stagnant_rounds >= options_.stagnation_patience) {
                report.stagnated = true;
                report.message = "convergence stagnated before tolerance";
                break;
            }
            if (iteration == options_.max_iterations) {
                report.reached_iteration_limit = true;
                report.message = "maximum iterations reached before tolerance";
            }
        }

        if (!report.converged && !report.stagnated && !report.reached_iteration_limit) {
            report.reached_iteration_limit = true;
            report.message = "maximum iterations reached before tolerance";
        }

        restore_original_scale();
        report.elapsed_ms = elapsed_ms(start, Clock::now());

        Result result;
        result.factors.dim0 = d0_;
        result.factors.dim1 = d1_;
        result.factors.dim2 = d2_;
        result.factors.rank = rank_;
        result.factors.mode0 = std::move(a_);
        result.factors.mode1 = std::move(b_);
        result.factors.mode2 = std::move(c_);
        result.report = report;
        return result;
    }

private:
    const double* tensor_;
    int d0_, d1_, d2_, rank_;
    Options options_;
    TensorStats stats_;
    double inv_scale_;
    std::vector<double> a_, b_, c_;
    std::vector<double> ha_, hb_, hc_;
    std::vector<double> p_bc_;
    std::vector<double> scaled_c_;
    std::vector<double> work_b_;
    std::vector<double> gram_, ata_, btb_, ctc_;
    std::size_t workspace_bytes_;

    static const char* backend_name() {
#if defined(NNCP_CBLAS_AVAILABLE)
#if defined(__APPLE__)
        return "apple-accelerate-serial-hals";
#else
        return "cblas-serial-hals";
#endif
#else
        return "portable-scalar-hals";
#endif
    }

    Result zero_result() {
        Result result;
        result.factors.dim0 = d0_;
        result.factors.dim1 = d1_;
        result.factors.dim2 = d2_;
        result.factors.rank = rank_;
        result.factors.mode0 = std::move(a_);
        result.factors.mode1 = std::move(b_);
        result.factors.mode2 = std::move(c_);
        result.report.initial_relative_error = 0.0;
        result.report.relative_error = 0.0;
        result.report.tolerance = options_.relative_tolerance;
        result.report.max_iterations = options_.max_iterations;
        result.report.rank = rank_;
        result.report.seed = options_.seed;
        result.report.converged = true;
        result.report.all_zero_tensor = true;
        result.report.tensor_elements = static_cast<std::size_t>(d0_) * d1_ * d2_;
        result.report.workspace_bytes = workspace_bytes_;
        result.report.backend = backend_name();
        result.report.message = "all-zero tensor; returned zero factors";
        return result;
    }

    void initialize_factors() {
        DeterministicRng rng(options_.seed);
        const double normalized_norm = std::sqrt(stats_.normalized_norm_squared);
        const double component_weight =
            normalized_norm / static_cast<double>(rank_);

        auto initialize_column = [&](std::vector<double>& factor, int rows, int component) {
            double norm_squared = 0.0;
            for (int row = 0; row < rows; ++row) {
                const double value = rng.positive_value();
                factor[static_cast<std::size_t>(row) * rank_ + component] = value;
                norm_squared += value * value;
            }
            const double norm = std::sqrt(norm_squared);
            const double jitter = 0.60 + 0.80 * rng.uniform01();
            const double column_norm =
                std::cbrt(std::max(component_weight * jitter, 1.0e-300));
            const double scale = column_norm / norm;
            for (int row = 0; row < rows; ++row) {
                factor[static_cast<std::size_t>(row) * rank_ + component] *= scale;
            }
        };

        for (int component = 0; component < rank_; ++component) {
            initialize_column(a_, d0_, component);
            initialize_column(b_, d1_, component);
            initialize_column(c_, d2_, component);
        }
        sanitize_factors();
    }

    void sanitize_factors() {
        for (std::vector<double>* factor : {&a_, &b_, &c_}) {
            for (double& value : *factor) {
                if (!std::isfinite(value) || value < 0.0) value = 0.0;
            }
        }
    }

    void refresh_grams() {
        gram_transpose_times_self(a_.data(), d0_, rank_, ata_.data());
        gram_transpose_times_self(b_.data(), d1_, rank_, btb_.data());
        gram_transpose_times_self(c_.data(), d2_, rank_, ctc_.data());
    }

    // Preserve the CP model while moving a column norm from source to target:
    // source_r <- source_r / ||source_r||, target_r <- target_r * ||source_r||.
    void transfer_column_scales(std::vector<double>& source, int source_rows,
                                std::vector<double>& target, int target_rows) {
        for (int component = 0; component < rank_; ++component) {
            long double norm_squared = 0.0L;
            for (int row = 0; row < source_rows; ++row) {
                const double value = source[static_cast<std::size_t>(row) * rank_ + component];
                norm_squared += static_cast<long double>(value) * value;
            }
            const double norm = static_cast<double>(sqrtl(norm_squared));
            if (!std::isfinite(norm) || norm <= 1.0e-300) continue;
            const double inverse_norm = 1.0 / norm;
            for (int row = 0; row < source_rows; ++row) {
                double& value = source[static_cast<std::size_t>(row) * rank_ + component];
                value *= inverse_norm;
                if (!std::isfinite(value) || value < 0.0) value = 0.0;
            }
            for (int row = 0; row < target_rows; ++row) {
                double& value = target[static_cast<std::size_t>(row) * rank_ + component];
                value *= norm;
                if (!std::isfinite(value) || value < 0.0) value = 0.0;
            }
        }
    }

    void build_bc_khatri_rao() {
        for (int j = 0; j < d1_; ++j) {
            const double* bj = b_.data() + static_cast<std::size_t>(j) * rank_;
            for (int k = 0; k < d2_; ++k) {
                const double* ck = c_.data() + static_cast<std::size_t>(k) * rank_;
                double* p = p_bc_.data() +
                            (static_cast<std::size_t>(j) * d2_ + k) * rank_;
                for (int r = 0; r < rank_; ++r) p[r] = bj[r] * ck[r];
            }
        }
    }

    void update_mode_a() {
        build_bc_khatri_rao();
        gemm_row_major(false, false, d0_, rank_, d1_ * d2_, inv_scale_,
                       tensor_, d1_ * d2_, p_bc_.data(), rank_, 0.0,
                       ha_.data(), rank_);
        gram_transpose_times_self(b_.data(), d1_, rank_, btb_.data());
        gram_transpose_times_self(c_.data(), d2_, rank_, ctc_.data());
        hadamard_product(btb_.data(), ctc_.data(), rank_, gram_.data());
        hals_update(a_.data(), d0_, rank_, ha_.data(), gram_.data(),
                    options_.inner_passes);
        sanitize_factors();
        if (options_.balance_column_scales) {
            transfer_column_scales(a_, d0_, b_, d1_);
        }
        gram_transpose_times_self(a_.data(), d0_, rank_, ata_.data());
    }

    void update_mode_b() {
        std::fill(hb_.begin(), hb_.end(), 0.0);
        for (int i = 0; i < d0_; ++i) {
            const double* ai = a_.data() + static_cast<std::size_t>(i) * rank_;
            for (int k = 0; k < d2_; ++k) {
                const double* ck = c_.data() + static_cast<std::size_t>(k) * rank_;
                double* scaled = scaled_c_.data() + static_cast<std::size_t>(k) * rank_;
                for (int r = 0; r < rank_; ++r) scaled[r] = ck[r] * ai[r];
            }
            const double* slab = tensor_ + static_cast<std::size_t>(i) * d1_ * d2_;
            gemm_row_major(false, false, d1_, rank_, d2_, inv_scale_,
                           slab, d2_, scaled_c_.data(), rank_, 1.0,
                           hb_.data(), rank_);
        }
        gram_transpose_times_self(a_.data(), d0_, rank_, ata_.data());
        hadamard_product(ata_.data(), ctc_.data(), rank_, gram_.data());
        hals_update(b_.data(), d1_, rank_, hb_.data(), gram_.data(),
                    options_.inner_passes);
        sanitize_factors();
        if (options_.balance_column_scales) {
            transfer_column_scales(b_, d1_, c_, d2_);
        }
        gram_transpose_times_self(b_.data(), d1_, rank_, btb_.data());
    }

    void update_mode_c() {
        mode2_mttkrp(tensor_, d0_, d1_, d2_, rank_, a_.data(), b_.data(),
                     inv_scale_, hc_.data(), work_b_.data());
        hadamard_product(ata_.data(), btb_.data(), rank_, gram_.data());
        hals_update(c_.data(), d2_, rank_, hc_.data(), gram_.data(),
                    options_.inner_passes);
        sanitize_factors();
        gram_transpose_times_self(c_.data(), d2_, rank_, ctc_.data());
    }

    double error_from_state(bool recompute_hc) {
        if (recompute_hc) {
            mode2_mttkrp(tensor_, d0_, d1_, d2_, rank_, a_.data(), b_.data(),
                         inv_scale_, hc_.data(), work_b_.data());
        }
        const double cross =
            std::inner_product(c_.begin(), c_.end(), hc_.begin(), 0.0);
        const double model_squared =
            model_norm_squared(ata_.data(), btb_.data(), ctc_.data(), rank_);
        double residual_squared =
            stats_.normalized_norm_squared - 2.0 * cross + model_squared;
        if (!std::isfinite(residual_squared)) {
            return std::numeric_limits<double>::infinity();
        }
        if (residual_squared < 0.0) {
            const double roundoff_floor =
                1.0e-12 * std::max(1.0, stats_.normalized_norm_squared);
            if (residual_squared > -roundoff_floor) {
                residual_squared = 0.0;
            } else {
                return std::numeric_limits<double>::infinity();
            }
        }
        return std::sqrt(residual_squared / stats_.normalized_norm_squared);
    }

    void restore_original_scale() {
        // Internal factors approximate X / scale. Scaling all three modes by
        // cbrt(scale) multiplies the CP product by scale and balances magnitudes.
        const double root_scale = std::cbrt(stats_.scale);
        if (!std::isfinite(root_scale) || root_scale <= 0.0) return;
        for (std::vector<double>* factor : {&a_, &b_, &c_}) {
            for (double& value : *factor) {
                value *= root_scale;
                if (!std::isfinite(value) || value < 0.0) value = 0.0;
            }
        }
    }
};

}  // namespace detail

inline Result factorize_cp(const double* tensor, int dim0, int dim1, int dim2,
                           const Options& options = Options{}) {
    detail::require_shape(dim0, dim1, dim2, options.rank);
    detail::validate_options(options);
    detail::configure_serial_backend();
    const std::size_t count = static_cast<std::size_t>(dim0) * dim1 * dim2;
    const detail::TensorStats stats = detail::inspect_tensor(tensor, count);
    detail::CpSolver solver(tensor, dim0, dim1, dim2, options, stats);
    return solver.run();
}

inline Result factorize_cp(const std::vector<double>& tensor, int dim0, int dim1,
                           int dim2, const Options& options = Options{}) {
    detail::require_shape(dim0, dim1, dim2, options.rank);
    if (tensor.size() != static_cast<std::size_t>(dim0) * dim1 * dim2) {
        throw InvalidArgumentError("tensor vector size does not match dimensions");
    }
    return factorize_cp(tensor.data(), dim0, dim1, dim2, options);
}

// Memory-efficient Frobenius relative error for row-major CP factors.
inline double relative_reconstruction_error(const double* tensor, int dim0, int dim1,
                                           int dim2, const Factors& factors) {
    if (factors.dim0 != dim0 || factors.dim1 != dim1 || factors.dim2 != dim2) {
        throw InvalidArgumentError("factor dimensions do not match tensor dimensions");
    }
    if (!factors.valid()) throw InvalidArgumentError("factor matrices have incorrect sizes");
    for (double value : factors.mode0) {
        if (!std::isfinite(value) || value < 0.0) throw InputTensorError("invalid mode0 factor");
    }
    for (double value : factors.mode1) {
        if (!std::isfinite(value) || value < 0.0) throw InputTensorError("invalid mode1 factor");
    }
    for (double value : factors.mode2) {
        if (!std::isfinite(value) || value < 0.0) throw InputTensorError("invalid mode2 factor");
    }

    detail::configure_serial_backend();
    const std::size_t count = static_cast<std::size_t>(dim0) * dim1 * dim2;
    const detail::TensorStats stats = detail::inspect_tensor(tensor, count);
    if (stats.scale == 0.0) return 0.0;

    const int rank = factors.rank;
    std::vector<double> hc(static_cast<std::size_t>(dim2) * rank);
    std::vector<double> work(static_cast<std::size_t>(dim1) * rank);
    std::vector<double> ata(rank * rank), btb(rank * rank), ctc(rank * rank);
    detail::mode2_mttkrp(tensor, dim0, dim1, dim2, rank, factors.mode0.data(),
                         factors.mode1.data(), 1.0, hc.data(), work.data());
    const double cross =
        std::inner_product(factors.mode2.begin(), factors.mode2.end(), hc.begin(), 0.0);
    detail::gram_transpose_times_self(factors.mode0.data(), dim0, rank, ata.data());
    detail::gram_transpose_times_self(factors.mode1.data(), dim1, rank, btb.data());
    detail::gram_transpose_times_self(factors.mode2.data(), dim2, rank, ctc.data());
    const double model_squared =
        detail::model_norm_squared(ata.data(), btb.data(), ctc.data(), rank);
    const double raw_norm_squared = static_cast<double>(stats.raw_norm_squared);
    double residual_squared = raw_norm_squared - 2.0 * cross + model_squared;
    if (residual_squared < 0.0) {
        if (residual_squared > -1.0e-10 * raw_norm_squared) return 0.0;
        return std::numeric_limits<double>::infinity();
    }
    return std::sqrt(residual_squared / raw_norm_squared);
}

}  // namespace nncp
