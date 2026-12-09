#include "sparse_solver.hpp"
#include "certify.hpp"
#include "dense.hpp"
#include "system.hpp"
#include "apple_direct.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <vector>

namespace gsb::detail {

namespace {

uint64_t rng_state = 0x9e3779b97f4a7c15ULL;

double random_unit() {
    uint64_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    rng_state = x;
    return static_cast<double>((x >> 11) * (1.0 / 9007199254740992.0)) - 0.5;
}

void transpose_column_to_row(const double* column_major, int n, int width,
                             std::vector<double>& row_major) {
    row_major.resize(static_cast<size_t>(n) * width);
    for (int row = 0; row < n; ++row) {
        for (int column = 0; column < width; ++column) {
            row_major[static_cast<size_t>(row) * width + column] =
                column_major[row + static_cast<size_t>(n) * column];
        }
    }
}

void transpose_row_to_column(const double* row_major, int n, int width,
                              std::vector<double>& column_major) {
    column_major.resize(static_cast<size_t>(n) * width);
    for (int row = 0; row < n; ++row) {
        for (int column = 0; column < width; ++column) {
            column_major[row + static_cast<size_t>(n) * column] =
                row_major[static_cast<size_t>(row) * width + column];
        }
    }
}

std::vector<double> block_spmv_column_fast(const CanonicalSparse& matrix,
                                           const double* column_x, int n, int width) {
    std::vector<double> row_x;
    std::vector<double> row_y;
    std::vector<double> column_y;
    transpose_column_to_row(column_x, n, width, row_x);
    row_y.resize(static_cast<size_t>(n) * width);
    spmv_block_row(matrix, row_x.data(), width, row_y.data());
    transpose_row_to_column(row_y.data(), n, width, column_y);
    return column_y;
}

struct Subspace {
    int n = 0;
    int columns = 0;
    std::vector<double> q;
    std::vector<double> rayleigh;

    void append_q(const std::vector<double>& q_block) {
        q.insert(q.end(), q_block.begin(), q_block.end());
        columns += static_cast<int>(q_block.size()) / n;
    }
};

struct RitzData {
    std::vector<double> theta;
    std::vector<double> eigenvectors;
    std::vector<double> x;
    std::vector<double> residual;
    ComputedMetrics metrics;
};

void symmetrize_in_place(double* matrix, int m) {
    for (int j = 0; j < m; ++j) {
        for (int i = 0; i < j; ++i) {
            const double average =
                0.5 * (matrix[i + m * j] + matrix[j + m * i]);
            matrix[i + m * j] = average;
            matrix[j + m * i] = average;
        }
    }
}

void copy_block_to_strided(const std::vector<double>& compact, int rows, int columns,
                           int row_offset, int column_offset, int leading_dimension,
                           std::vector<double>& destination) {
    for (int j = 0; j < columns; ++j) {
        for (int i = 0; i < rows; ++i) {
            destination[(row_offset + i) +
                         static_cast<size_t>(leading_dimension) * (column_offset + j)] =
                compact[i + static_cast<size_t>(rows) * j];
        }
    }
}

void update_rayleigh_with_block(Subspace& subspace, int old_columns, int width,
                                const std::vector<double>& new_k_block) {
    const int n = subspace.n;
    const int new_columns = old_columns + width;
    std::vector<double> rayleigh(static_cast<size_t>(new_columns) * new_columns, 0.0);
    if (old_columns > 0) {
        copy_block_to_strided(subspace.rayleigh, old_columns, old_columns,
                              0, 0, new_columns, rayleigh);

        std::vector<double> cross(static_cast<size_t>(old_columns) * width);
        const double* new_kq = new_k_block.data();
        dense_atb(n, old_columns, width, subspace.q.data(), new_kq,
                  cross.data());
        copy_block_to_strided(cross, old_columns, width, 0, old_columns,
                              new_columns, rayleigh);
        for (int j = 0; j < width; ++j) {
            for (int i = 0; i < old_columns; ++i) {
                rayleigh[(old_columns + j) +
                         static_cast<size_t>(new_columns) * i] =
                    rayleigh[i +
                             static_cast<size_t>(new_columns) * (old_columns + j)];
            }
        }
    }

    std::vector<double> new_block_h(static_cast<size_t>(width) * width);
    const double* new_q =
        subspace.q.data() + static_cast<size_t>(n) * old_columns;
    dense_atb(n, width, width, new_q, new_k_block.data(), new_block_h.data());
    copy_block_to_strided(new_block_h, width, width, old_columns, old_columns,
                          new_columns, rayleigh);
    symmetrize_in_place(rayleigh.data(), new_columns);
    subspace.rayleigh.swap(rayleigh);
}

void solve_R_transpose_matrix(int m, const double* upper_r, const double* b,
                              std::vector<double>& x) {
    x.assign(static_cast<size_t>(m) * m, 0.0);
    for (int column = 0; column < m; ++column) {
        for (int row = 0; row < m; ++row) {
            double value = b[row + static_cast<size_t>(m) * column];
            for (int known = 0; known < row; ++known) {
                value -= upper_r[known + static_cast<size_t>(m) * row] *
                         x[known + static_cast<size_t>(m) * column];
            }
            x[row + static_cast<size_t>(m) * column] =
                value / upper_r[row + static_cast<size_t>(m) * row];
        }
    }
}

void add_m_orthonormal_block(Subspace& subspace,
                             const CanonicalSparse& stiffness,
                             const CanonicalSparse& mass,
                             std::vector<double> block) {
    const int n = subspace.n;
    const int width = static_cast<int>(block.size()) / n;
    const bool timing = std::getenv("GSB_TIMING") != nullptr;
    const double phase_start = monotonic_seconds();
    double t_mspmv = 0.0, t_mgs = 0.0, t_qr = 0.0, t_kspmv = 0.0;
    std::vector<double> m_row_input;
    std::vector<double> m_row_output;
    transpose_column_to_row(block.data(), n, width, m_row_input);
    m_row_output.resize(static_cast<size_t>(n) * width);
    spmv_block_row(mass, m_row_input.data(), width, m_row_output.data());
    std::vector<double> m_block;
    transpose_row_to_column(m_row_output.data(), n, width, m_block);
    t_mspmv += monotonic_seconds() - phase_start;

    std::vector<double> coefficients(static_cast<size_t>(subspace.columns) * width);
    std::vector<double> correction(static_cast<size_t>(n) * width);
    const double mgs_start = monotonic_seconds();

    for (int pass = 0; pass < 2; ++pass) {
        if (subspace.columns > 0) {
            dense_atb(n, subspace.columns, width, subspace.q.data(),
                      m_block.data(), coefficients.data());
            dense_mm(n, subspace.columns, width, subspace.q.data(),
                     coefficients.data(), correction.data());
            for (std::size_t i = 0; i < block.size(); ++i) block[i] -= correction[i];
            m_block = block_spmv_column_fast(mass, block.data(), n, width);
        }
    }
    t_mgs = monotonic_seconds() - mgs_start;

    std::vector<double> gram(static_cast<size_t>(width) * width);
    dense_atb(n, width, width, block.data(), m_block.data(), gram.data());
    symmetrize_in_place(gram.data(), width);
    const double qr_start = monotonic_seconds();
    if (!cholesky_upper(gram.data(), width)) {
        throw SolverError(ErrorCode::NonPositiveDefiniteMass,
                          "mass-weighted block Gram factorization failed; mass matrix "
                          "is not positive definite or the search block is rank deficient");
    }
    solve_right_upper(n, width, gram.data(), block.data(), block.data());
    solve_right_upper(n, width, gram.data(), m_block.data(), m_block.data());
    t_qr = monotonic_seconds() - qr_start;

    std::vector<double> k_block =
        block_spmv_column_fast(stiffness, block.data(), n, width);
    t_kspmv = monotonic_seconds() - qr_start - t_qr;
    const int old_columns = subspace.columns;
    subspace.append_q(block);
    update_rayleigh_with_block(subspace, old_columns, width, k_block);
    if (timing) {
        std::fprintf(stderr,
                     "add b=%d p=%d mspmv=%.4f mgs=%.4f qr=%.4f kspmv=%.4f total=%.4f\n",
                     width, subspace.columns - width, t_mspmv, t_mgs, t_qr,
                     t_kspmv, monotonic_seconds() - phase_start);
    }
}

RitzData compute_ritz(const Subspace& subspace,
                      const CanonicalSparse& stiffness,
                      const CanonicalSparse& mass,
                      int requested) {
    const int n = subspace.n;
    const int p = subspace.columns;
    RitzData result;
    result.theta.resize(p);
    result.eigenvectors.resize(static_cast<size_t>(p) * p);

    std::vector<double> projected = subspace.rayleigh;
    symmetrize_in_place(projected.data(), p);
    if (!symmetric_eigen(projected.data(), p, result.theta.data(),
                        result.eigenvectors.data())) {
        throw SolverError(ErrorCode::SolverConvergenceFailure,
                          "Rayleigh-Ritz dense eigensolver failed");
    }
    result.theta.resize(requested);

    result.x.resize(static_cast<size_t>(n) * requested);
    dense_mm(n, p, requested, subspace.q.data(), result.eigenvectors.data(),
             result.x.data());
    std::vector<double> kx =
        block_spmv_column_fast(stiffness, result.x.data(), n, requested);
    std::vector<double> mx =
        block_spmv_column_fast(mass, result.x.data(), n, requested);

    result.residual = kx;
    for (int j = 0; j < requested; ++j) {
        dense_axpy(n, -result.theta[j],
                   mx.data() + static_cast<size_t>(n) * j,
                   result.residual.data() + static_cast<size_t>(n) * j);
    }
    result.metrics = metrics_from_products(
        stiffness, mass, result.theta, result.x, kx, mx);
    return result;
}

void thick_restart(Subspace& subspace, int keep,
                   const std::vector<double>& eigenvectors,
                   const CanonicalSparse& mass) {
    keep = std::min(keep, subspace.columns);
    if (keep == subspace.columns) return;
    const int n = subspace.n;
    const int old_p = subspace.columns;

    std::vector<double> h_times_c(static_cast<size_t>(old_p) * keep);
    std::vector<double> h_reduced(static_cast<size_t>(keep) * keep);
    dense_mm(old_p, old_p, keep, subspace.rayleigh.data(),
             eigenvectors.data(), h_times_c.data());
    dense_atb(old_p, keep, keep, eigenvectors.data(), h_times_c.data(),
              h_reduced.data());

    std::vector<double> q(static_cast<size_t>(n) * keep);
    dense_mm(n, old_p, keep, subspace.q.data(), eigenvectors.data(),
             q.data());
    std::vector<double> mq = block_spmv_column_fast(mass, q.data(), n, keep);

    std::vector<double> gram(static_cast<size_t>(keep) * keep);
    dense_atb(n, keep, keep, q.data(), mq.data(), gram.data());
    symmetrize_in_place(gram.data(), keep);
    if (!cholesky_upper(gram.data(), keep)) {
        throw SolverError(ErrorCode::NonPositiveDefiniteMass,
                          "mass Gram factorization failed during thick restart");
    }
    solve_right_upper(n, keep, gram.data(), q.data(), q.data());

    std::vector<double> h_after_right(static_cast<size_t>(keep) * keep);
    solve_right_upper(keep, keep, gram.data(), h_reduced.data(),
                      h_after_right.data());
    std::vector<double> h_new;
    solve_R_transpose_matrix(keep, gram.data(), h_after_right.data(), h_new);

    subspace.q.swap(q);
    subspace.rayleigh.swap(h_new);
    subspace.columns = keep;
}

std::vector<double> diagonal_diagnostics(const CanonicalSparse& matrix) {
    std::vector<double> diagonal(matrix.n, 0.0);
    for (int row = 0; row < matrix.n; ++row) {
        for (int k = matrix.offset[row]; k < matrix.offset[row + 1]; ++k) {
            if (matrix.index[k] == row) {
                diagonal[row] = matrix.value[k];
                break;
            }
        }
    }
    return diagonal;
}

CanonicalSparse build_shifted_matrix(const CanonicalSparse& stiffness,
                                     const CanonicalSparse& mass,
                                     double shift) {
    const int n = stiffness.n;
    CanonicalSparse shifted;
    shifted.n = n;
    shifted.offset.resize(n + 1);
    shifted.index.reserve(stiffness.index.size() + mass.index.size());
    shifted.value.reserve(stiffness.value.size() + mass.value.size());
    for (int row = 0; row < n; ++row) {
        shifted.offset[row] = static_cast<int>(shifted.index.size());
        int k = stiffness.offset[row];
        const int k_end = stiffness.offset[row + 1];
        int m = mass.offset[row];
        const int m_end = mass.offset[row + 1];
        while (k < k_end || m < m_end) {
            const int k_col = (k < k_end ? stiffness.index[k] : std::numeric_limits<int>::max());
            const int m_col = (m < m_end ? mass.index[m] : std::numeric_limits<int>::max());
            if (k_col == m_col) {
                shifted.index.push_back(k_col);
                shifted.value.push_back(stiffness.value[k] + shift * mass.value[m]);
                ++k;
                ++m;
            } else if (k_col < m_col) {
                shifted.index.push_back(k_col);
                shifted.value.push_back(stiffness.value[k]);
                ++k;
            } else {
                shifted.index.push_back(m_col);
                shifted.value.push_back(shift * mass.value[m]);
                ++m;
            }
        }
    }
    shifted.offset[n] = static_cast<int>(shifted.index.size());
    return shifted;
}

std::vector<double> make_diagonal_correction(const RitzData& ritz,
                                             const std::vector<double>& diag_k,
                                             const std::vector<double>& diag_m,
                                             int n, int k) {
    std::vector<double> correction(static_cast<size_t>(n) * k);
    for (int j = 0; j < k; ++j) {
        const double lambda = ritz.theta[j];
        double* column = correction.data() + static_cast<size_t>(n) * j;
        const double* residual = ritz.residual.data() + static_cast<size_t>(n) * j;
        for (int row = 0; row < n; ++row) {
            double denominator = diag_k[row] - lambda * diag_m[row];
            const double scale =
                std::max(1.0, std::abs(diag_k[row]) + std::abs(lambda) * std::abs(diag_m[row]));
            if (!std::isfinite(denominator) || std::abs(denominator) < 1.0e-14 * scale) {
                denominator = (denominator < 0.0 ? -1.0 : 1.0) * 1.0e-14 * scale;
            }
            column[row] = residual[row] / denominator;
        }
    }
    return correction;
}

SolveResult finalize_result(const Subspace& subspace,
                            RitzData ritz,
                            const CanonicalSparse& stiffness,
                            const CanonicalSparse& mass,
                            const SolverOptions& options,
                            double start_time,
                            int iterations,
                            bool used_direct) {
    const int n = stiffness.n;
    const int k = options.requested_eigenpairs;

    std::vector<double> x = std::move(ritz.x);
    std::vector<double> mx = block_spmv_column_fast(mass, x.data(), n, k);

    std::vector<double> gram(static_cast<size_t>(k) * k);
    dense_atb(n, k, k, x.data(), mx.data(), gram.data());
    symmetrize_in_place(gram.data(), k);
    if (!cholesky_upper(gram.data(), k)) {
        throw SolverError(ErrorCode::NonPositiveDefiniteMass,
                          "final mass normalization failed");
    }
    solve_right_upper(n, k, gram.data(), x.data(), x.data());
    solve_right_upper(n, k, gram.data(), mx.data(), mx.data());

    std::vector<double> kx = block_spmv_column_fast(stiffness, x.data(), n, k);
    std::vector<double> rayleigh(static_cast<size_t>(k) * k);
    dense_atb(n, k, k, x.data(), kx.data(), rayleigh.data());
    symmetrize_in_place(rayleigh.data(), k);

    std::vector<double> values(k);
    std::vector<double> vectors(static_cast<size_t>(k) * k);
    if (!symmetric_eigen(rayleigh.data(), k, values.data(), vectors.data())) {
        throw SolverError(ErrorCode::SolverConvergenceFailure,
                          "final Rayleigh-Ritz decomposition failed");
    }

    SolveResult result;
    result.eigenvalues = values;
    result.eigenvectors.resize(static_cast<size_t>(n) * k);
    dense_mm(n, k, k, x.data(), vectors.data(), result.eigenvectors.data());

    std::vector<double> final_kx =
        block_spmv_column_fast(stiffness, result.eigenvectors.data(), n, k);
    std::vector<double> final_mx =
        block_spmv_column_fast(mass, result.eigenvectors.data(), n, k);
    const auto metrics = metrics_from_products(
        stiffness, mass, result.eigenvalues, result.eigenvectors,
        final_kx, final_mx);
    result.residual_norms = metrics.residual_norms;
    result.max_normalized_residual = metrics.max_normalized_residual;
    result.max_mass_orthogonality = metrics.max_mass_orthogonality;
    result.iterations = iterations;
    result.subspace_dimension = subspace.columns;
    result.used_direct_shift = used_direct;
    result.elapsed_seconds = monotonic_seconds() - start_time;
    result.peak_rss_bytes = peak_rss_bytes();

    if (options.strict_accuracy &&
        (result.max_normalized_residual > 1.0e-11 ||
         result.max_mass_orthogonality > 1.0e-11)) {
        throw SolverError(ErrorCode::SolverConvergenceFailure,
                          "returned eigenpairs did not meet the 1e-11 accuracy contract");
    }
    return result;
}

SolveResult solve_diagonal_mass_krylov(const CanonicalSparse& stiffness,
                                        const CanonicalSparse& mass,
                                        const std::vector<double>& diagonal_mass,
                                        const SolverOptions& options,
                                        double start_time) {
    const int n = stiffness.n;
    const int k = options.requested_eigenpairs;
    const int block_width = std::clamp(options.block_size, k, std::min(64, n));
    const int target_dimension = std::max(4 * k, options.max_subspace_dimension);
    int block_count = (target_dimension + block_width - 1) / block_width;
    block_count = std::clamp(block_count, 3, 8);
    const int subspace_dimension = block_count * block_width;

    std::vector<double> inverse_sqrt_mass(n);
    for (int row = 0; row < n; ++row) {
        if (!(diagonal_mass[row] > 0.0) || !std::isfinite(diagonal_mass[row])) {
            throw SolverError(ErrorCode::NonPositiveDefiniteMass,
                              "diagonal mass matrix contains a non-positive entry");
        }
        inverse_sqrt_mass[row] = 1.0 / std::sqrt(diagonal_mass[row]);
    }

    std::vector<double> q(static_cast<size_t>(n) * subspace_dimension, 0.0);
    std::vector<double> initial(static_cast<size_t>(n) * block_width);
    for (double& value : initial) value = random_unit();
    std::vector<double> initial_gram(static_cast<size_t>(block_width) * block_width);
    dense_atb(n, block_width, block_width, initial.data(), initial.data(),
              initial_gram.data());
    symmetrize_in_place(initial_gram.data(), block_width);
    if (!cholesky_upper(initial_gram.data(), block_width)) {
        throw SolverError(ErrorCode::NonPositiveDefiniteMass,
                          "initial block Gram factorization failed");
    }
    solve_right_upper(n, block_width, initial_gram.data(), initial.data(),
                      q.data());

    std::vector<double> projected(
        static_cast<size_t>(subspace_dimension) * subspace_dimension, 0.0);

    for (int block = 0; block < block_count; ++block) {
        const double* q_block =
            q.data() + static_cast<size_t>(n) * block * block_width;

        std::vector<double> scaled_input(static_cast<size_t>(n) * block_width);
        for (int column = 0; column < block_width; ++column) {
            const double* input_column =
                q_block + static_cast<size_t>(n) * column;
            double* scaled_column =
                scaled_input.data() + static_cast<size_t>(n) * column;
            for (int row = 0; row < n; ++row) {
                scaled_column[row] = input_column[row] * inverse_sqrt_mass[row];
            }
        }

        std::vector<double> scaled_product =
            block_spmv_column_fast(stiffness, scaled_input.data(), n, block_width);
        std::vector<double> operator_product(
            static_cast<size_t>(n) * block_width);
        for (int column = 0; column < block_width; ++column) {
            const double* product_column =
                scaled_product.data() + static_cast<size_t>(n) * column;
            double* output_column =
                operator_product.data() + static_cast<size_t>(n) * column;
            for (int row = 0; row < n; ++row) {
                output_column[row] = product_column[row] * inverse_sqrt_mass[row];
            }
        }

        std::vector<double> column_projection(
            static_cast<size_t>(subspace_dimension) * block_width);
        dense_atb(n, subspace_dimension, block_width, q.data(),
                  operator_product.data(), column_projection.data());
        copy_block_to_strided(column_projection, subspace_dimension, block_width,
                              0, block * block_width, subspace_dimension,
                              projected);

        const int filled_columns = (block + 1) * block_width;
        std::vector<double> coefficients(
            static_cast<size_t>(filled_columns) * block_width);
        std::vector<double> projection(
            static_cast<size_t>(n) * block_width);
        dense_atb(n, filled_columns, block_width, q.data(),
                  operator_product.data(), coefficients.data());
        dense_mm(n, filled_columns, block_width, q.data(), coefficients.data(),
                projection.data());

        std::vector<double> residual = operator_product;
        for (std::size_t i = 0; i < residual.size(); ++i) {
            residual[i] -= projection[i];
        }
        if (std::getenv("GSB_DEBUG") != nullptr) {
            double residual_square = 0.0;
            for (double value : residual) residual_square += value * value;
            std::fprintf(stderr, "krylov step=%d qcols=%d residualNorm=%.6e\n",
                         block, filled_columns, std::sqrt(residual_square));
        }

        if (block + 1 < block_count) {
            std::vector<double> gram(
                static_cast<size_t>(block_width) * block_width);
            dense_atb(n, block_width, block_width, residual.data(),
                      residual.data(), gram.data());
            symmetrize_in_place(gram.data(), block_width);
            if (!cholesky_upper(gram.data(), block_width)) {
                throw SolverError(ErrorCode::SolverConvergenceFailure,
                                  "block Krylov normalization failed");
            }
            double* next_block =
                q.data() +
                static_cast<size_t>(n) * (block + 1) * block_width;
            solve_right_upper(n, block_width, gram.data(), residual.data(),
                              next_block);
            if (std::getenv("GSB_DEBUG") != nullptr) {
                double next_square = 0.0;
                for (std::size_t i = 0; i < static_cast<size_t>(n) * block_width; ++i) {
                    next_square += next_block[i] * next_block[i];
                }
                std::fprintf(stderr, "  next Q norm^2=%.6e gramDiag0=%.6e\n",
                             next_square, gram[0]);
            }
        }
    }

    if (std::getenv("GSB_DEBUG") != nullptr) {
        std::vector<double> q_gram(static_cast<size_t>(subspace_dimension) *
                                  subspace_dimension);
        dense_atb(n, subspace_dimension, subspace_dimension, q.data(), q.data(),
                 q_gram.data());
        double q_orth = 0.0;
        for (int j = 0; j < subspace_dimension; ++j) {
            for (int i = 0; i < subspace_dimension; ++i) {
                q_orth = std::max(
                    q_orth,
                    std::abs(q_gram[i + static_cast<size_t>(subspace_dimension) * j] -
                             (i == j ? 1.0 : 0.0)));
            }
        }
        std::fprintf(stderr, "krylov Q orth=%.3e Hdiag0=%.12g\n", q_orth,
                      projected[0]);
    }
    symmetrize_in_place(projected.data(), subspace_dimension);
    std::vector<double> eigenvalues(subspace_dimension);
    std::vector<double> eigenvectors(
        static_cast<size_t>(subspace_dimension) * subspace_dimension);
    if (!symmetric_eigen(projected.data(), subspace_dimension,
                         eigenvalues.data(), eigenvectors.data())) {
        throw SolverError(ErrorCode::SolverConvergenceFailure,
                          "block Krylov Rayleigh-Ritz failed");
    }

    RitzData ritz;
    ritz.theta.assign(eigenvalues.begin(), eigenvalues.begin() + k);
    ritz.eigenvectors = std::move(eigenvectors);
    std::vector<double> transformed_y(static_cast<size_t>(n) * k);
    dense_mm(n, subspace_dimension, k, q.data(), ritz.eigenvectors.data(),
             transformed_y.data());
    ritz.x.resize(static_cast<size_t>(n) * k);
    for (int column = 0; column < k; ++column) {
        for (int row = 0; row < n; ++row) {
            ritz.x[row + static_cast<size_t>(n) * column] =
                transformed_y[row + static_cast<size_t>(n) * column] *
                inverse_sqrt_mass[row];
        }
    }
    if (std::getenv("GSB_DEBUG") != nullptr) {
        const auto debug_metrics =
            compute_metrics(stiffness, mass, ritz.theta, ritz.x);
        std::fprintf(stderr,
                     "krylov p=%d Htheta0=%.12g HthetaK=%.12g ritzRes=%.3e ritzOrth=%.3e\n",
                     subspace_dimension, ritz.theta.front(), ritz.theta.back(),
                     debug_metrics.max_normalized_residual,
                     debug_metrics.max_mass_orthogonality);
        for (int j = 0; j < 6; ++j) {
            std::fprintf(stderr, "  Hlam[%d]=%.12g metric=%.3e\n", j,
                         ritz.theta[j], debug_metrics.residual_norms[j]);
        }
    }

    Subspace subspace;
    subspace.n = n;
    subspace.columns = subspace_dimension;
    subspace.q = std::move(q);
    return finalize_result(subspace, std::move(ritz), stiffness, mass, options,
                           start_time, block_count, false);
}

}  // namespace

SolveResult solve_sparse(const CanonicalSparse& stiffness,
                         const CanonicalSparse& mass,
                         const SolverOptions& options_input) {
    SolverOptions options = options_input;
    const double start = monotonic_seconds();
    const int n = stiffness.n;
    const int k = options.requested_eigenpairs;
    options.block_size = std::clamp(options.block_size, k, n);
    options.max_subspace_dimension =
        std::clamp(options.max_subspace_dimension, options.block_size, n);

    std::vector<double> diagonal_mass(n, 0.0);
    bool mass_is_diagonal = true;
    for (int row = 0; row < n; ++row) {
        const int begin = mass.offset[row];
        const int end = mass.offset[row + 1];
        if (end - begin != 1 || mass.index[begin] != row ||
            !(mass.value[begin] > 0.0) || !std::isfinite(mass.value[begin])) {
            mass_is_diagonal = false;
            break;
        }
        diagonal_mass[row] = mass.value[begin];
    }
    if (mass_is_diagonal && std::getenv("GSB_EXPERIMENTAL_KRYLOV") != nullptr) {
        return solve_diagonal_mass_krylov(stiffness, mass, diagonal_mass,
                                          options, start);
    }

    rng_state = 0x9e3779b97f4a7c15ULL ^ static_cast<uint64_t>(n) * 0xd1b54a32d192ed03ULL;

    Subspace subspace;
    subspace.n = n;
    subspace.q.reserve(static_cast<size_t>(n) * options.max_subspace_dimension);

    const int initial_width = std::min(n, std::max(k + 16, options.block_size));
    std::vector<double> initial(static_cast<size_t>(n) * initial_width);
    for (double& value : initial) value = random_unit();
    add_m_orthonormal_block(subspace, stiffness, mass, std::move(initial));

    const std::vector<double> diag_k = diagonal_diagnostics(stiffness);
    const std::vector<double> diag_m = diagonal_diagnostics(mass);
    std::vector<double> ratios;
    ratios.reserve(n);
    for (int row = 0; row < n; ++row) {
        if (diag_m[row] > 0.0 && std::isfinite(diag_k[row]) && std::isfinite(diag_m[row])) {
            ratios.push_back(std::abs(diag_k[row]) / diag_m[row]);
        }
    }
    double lambda_scale = 1.0;
    if (!ratios.empty()) {
        std::nth_element(ratios.begin(), ratios.begin() + ratios.size() / 2,
                         ratios.end());
        lambda_scale = std::max(1.0, ratios[ratios.size() / 2]);
    }

    std::unique_ptr<AppleSparseCholesky> direct;
    CanonicalSparse shifted;
    bool direct_ready = false;
#if defined(GSB_HAVE_ACCELERATE)
    if (options.use_direct_shift) {
        const double shift = options.shift_fraction * lambda_scale;
        const double direct_setup_start = monotonic_seconds();
        shifted = build_shifted_matrix(stiffness, mass, shift);
        direct = std::make_unique<AppleSparseCholesky>();
        const double build_shift_time = monotonic_seconds() - direct_setup_start;
        const double factor_start = monotonic_seconds();
        if (direct->factor(shifted)) {
            direct_ready = true;
            if (std::getenv("GSB_TIMING") != nullptr) {
                std::fprintf(stderr,
                             "direct shift=%.3e build=%.4f factor=%.4f factorBytes=%zu rss=%llu\n",
                             shift, build_shift_time, monotonic_seconds() - factor_start,
                             direct->factor_storage_bytes(),
                             static_cast<unsigned long long>(peak_rss_bytes()));
            }
        }
    }
#endif

    RitzData latest = compute_ritz(subspace, stiffness, mass, k);
    int iterations = 0;

    for (int outer = 0; outer < options.max_iterations; ++outer) {
        iterations = outer + 1;
        if (std::getenv("GSB_DEBUG") != nullptr) {
            std::fprintf(stderr,
                         "iter %03d p=%d res=%.6e orth=%.3e theta0=%.6e thetaK=%.6e\n",
                         outer + 1, subspace.columns,
                         latest.metrics.max_normalized_residual,
                         latest.metrics.max_mass_orthogonality,
                         latest.theta.front(), latest.theta.back());
        }
        const bool residual_converged =
            latest.metrics.max_normalized_residual <= options.residual_tolerance;
        const bool basis_orthogonal =
            latest.metrics.max_mass_orthogonality < 1.0e-9;
        if (residual_converged && basis_orthogonal) {
            break;
        }

        std::vector<double> correction(static_cast<size_t>(n) * k);
        bool direct_correction = false;
#if defined(GSB_HAVE_ACCELERATE)
        if (direct_ready && outer < std::min(24, options.max_iterations)) {
            direct_correction = direct->solve_block(
                latest.residual.data(), correction.data(), k);
        }
#endif
        if (!direct_correction) {
            correction = make_diagonal_correction(latest, diag_k, diag_m, n, k);
        }

        if (subspace.columns + k > options.max_subspace_dimension) {
            const int keep = std::min(
                subspace.columns,
                std::max(2 * k, k + 16));
            thick_restart(subspace, keep, latest.eigenvectors, mass);
            subspace.q.reserve(
                static_cast<size_t>(n) * options.max_subspace_dimension);
        }

        add_m_orthonormal_block(subspace, stiffness, mass, std::move(correction));
        latest = compute_ritz(subspace, stiffness, mass, k);
        if (std::getenv("GSB_DEBUG") != nullptr) {
            std::fprintf(stderr,
                         "  -> added k=%d direct=%d p=%d newres=%.6e neworth=%.3e\n",
                         k, static_cast<int>(direct_correction), subspace.columns,
                         latest.metrics.max_normalized_residual,
                         latest.metrics.max_mass_orthogonality);
        }

        if (latest.metrics.max_normalized_residual <= options.residual_tolerance &&
            latest.metrics.max_mass_orthogonality < 1.0e-9) {
            ++iterations;
            break;
        }
    }

    return finalize_result(subspace, std::move(latest), stiffness, mass, options, start,
                           iterations, direct_ready);
}

}  // namespace gsb::detail
