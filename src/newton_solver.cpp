#include "sparse_lp/newton_solver.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace slp {

namespace {

double nowSeconds() {
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

FactorStatus factorDenseMatrix(std::vector<double>& matrix, std::vector<int>& ipiv,
                              int k, double tolerance) {
    ipiv.assign(k, 0);
    for (int col = 0; col < k; ++col) {
        int pivot_row = col;
        double best = std::abs(matrix[static_cast<std::size_t>(col) * k + col]);
        for (int row = col + 1; row < k; ++row) {
            const double value = std::abs(matrix[static_cast<std::size_t>(row) * k + col]);
            if (value > best) {
                best = value;
                pivot_row = row;
            }
        }
        if (!std::isfinite(best) || best <= tolerance) {
            return FactorStatus::StructurallySingular;
        }
        if (pivot_row != col) {
            for (int j = 0; j < k; ++j) {
                std::swap(matrix[static_cast<std::size_t>(col) * k + j],
                          matrix[static_cast<std::size_t>(pivot_row) * k + j]);
            }
        }
        ipiv[col] = pivot_row;
        const double pivot = matrix[static_cast<std::size_t>(col) * k + col];
        for (int row = col + 1; row < k; ++row) {
            double& multiplier = matrix[static_cast<std::size_t>(row) * k + col];
            multiplier /= pivot;
            for (int j = col + 1; j < k; ++j) {
                matrix[static_cast<std::size_t>(row) * k + j] -=
                    multiplier * matrix[static_cast<std::size_t>(col) * k + j];
            }
        }
    }
    return FactorStatus::Ok;
}

void solveDenseFactorized(const std::vector<double>& lu, const std::vector<int>& ipiv,
                         int k, std::vector<double>& rhs) {
    for (int col = 0; col < k; ++col) {
        std::swap(rhs[col], rhs[ipiv[col]]);
    }
    for (int i = 0; i < k; ++i) {
        for (int j = 0; j < i; ++j) {
            rhs[i] -= lu[static_cast<std::size_t>(i) * k + j] * rhs[j];
        }
    }
    for (int i = k - 1; i >= 0; --i) {
        for (int j = i + 1; j < k; ++j) {
            rhs[i] -= lu[static_cast<std::size_t>(i) * k + j] * rhs[j];
        }
        rhs[i] /= lu[static_cast<std::size_t>(i) * k + i];
    }
}

}  // namespace

SparseNewtonSolver::SparseNewtonSolver(const SparseMatrix& matrix, NewtonOptions options)
    : a_(matrix), options_(std::move(options)), m_(matrix.rows()), n_(matrix.cols()) {
    const double start = nowSeconds();
    classifyDenseColumns();
    buildPatternAndPlan();

    OrderingKind ordering = options_.ordering;
    std::vector<int> permutation =
        computeOrdering(m_, core_col_ptr_, core_row_ind_, ordering);
    chol_ = std::make_unique<SparseCholesky>(m_, core_col_ptr_, core_row_ind_,
                                             std::move(permutation));
    chol_->setRegularization(options_.cholesky_regularization);
    double symbolic_seconds = 0.0;
    chol_->analyze(symbolic_seconds);
    (void)symbolic_seconds;
    setup_seconds_ = nowSeconds() - start;
}

void SparseNewtonSolver::classifyDenseColumns() {
    is_dense_.assign(static_cast<std::size_t>(n_), 0);
    if (!options_.dense_columns.empty()) {
        dense_cols_ = options_.dense_columns;
        std::sort(dense_cols_.begin(), dense_cols_.end());
        dense_cols_.erase(std::unique(dense_cols_.begin(), dense_cols_.end()),
                          dense_cols_.end());
        for (int col : dense_cols_) {
            if (col < 0 || col >= n_) throw std::out_of_range("dense column index out of range");
            is_dense_[col] = 1;
        }
    } else {
        int threshold = options_.dense_nnz_threshold;
        if (threshold <= 0) threshold = std::max(64, m_ / 64);
        threshold = std::max(threshold, 1);
        dense_cols_ = a_.denseColumns(threshold);
        for (int col : dense_cols_) is_dense_[col] = 1;

        // Any genuinely huge column is always handled by the rank-k path.
        for (int col = 0; col < n_; ++col) {
            if (!is_dense_[col] && a_.columnNnz(col) >= 65535) {
                dense_cols_.push_back(col);
                is_dense_[col] = 1;
            }
        }
        std::sort(dense_cols_.begin(), dense_cols_.end());
        dense_cols_.erase(std::unique(dense_cols_.begin(), dense_cols_.end()),
                          dense_cols_.end());
    }

    sparse_cols_.reserve(n_ - static_cast<int>(dense_cols_.size()));
    for (int col = 0; col < n_; ++col) {
        if (!is_dense_[col]) sparse_cols_.push_back(col);
    }
}

void SparseNewtonSolver::buildPatternAndPlan() {
    const auto& csc_ptr = a_.colPtr();
    const auto& csc_row = a_.rowInd();

    std::vector<std::vector<int>> core_rows(static_cast<std::size_t>(m_));
    for (int col : sparse_cols_) {
        const int begin = csc_ptr[col];
        const int end = csc_ptr[col + 1];
        const int degree = end - begin;
        for (int t = 0; t < degree; ++t) {
            const int r1 = csc_row[begin + t];
            for (int u = t; u < degree; ++u) {
                const int r2 = csc_row[begin + u];
                const int low = std::min(r1, r2);
                const int high = std::max(r1, r2);
                core_rows[low].push_back(high);
            }
        }
    }

    core_col_ptr_.assign(static_cast<std::size_t>(m_) + 1, 0);
    for (int row = 0; row < m_; ++row) {
        auto& entries = core_rows[row];
        std::sort(entries.begin(), entries.end());
        entries.erase(std::unique(entries.begin(), entries.end()), entries.end());
        core_col_ptr_[row + 1] =
            core_col_ptr_[row] + static_cast<int>(entries.size());
    }

    core_row_ind_.reserve(core_col_ptr_[m_]);
    for (int row = 0; row < m_; ++row) {
        core_row_ind_.insert(core_row_ind_.end(), core_rows[row].begin(),
                              core_rows[row].end());
    }
    core_values_.assign(core_row_ind_.size(), 0.0);

    contributions_.reserve(static_cast<std::size_t>(
        static_cast<long long>(core_row_ind_.size()) * 2));
    plan_column_.reserve(sparse_cols_.size());
    plan_offset_.reserve(sparse_cols_.size() + 1);
    plan_offset_.push_back(0);

    for (int col : sparse_cols_) {
        plan_column_.push_back(col);
        const int begin = csc_ptr[col];
        const int degree = csc_ptr[col + 1] - begin;
        for (int t = 0; t < degree; ++t) {
            const int r1 = csc_row[begin + t];
            for (int u = t; u < degree; ++u) {
                const int r2 = csc_row[begin + u];
                const int low = std::min(r1, r2);
                const int high = std::max(r1, r2);
                const auto segment_begin = core_row_ind_.begin() + core_col_ptr_[low];
                const auto segment_end = core_row_ind_.begin() + core_col_ptr_[low + 1];
                const auto it = std::lower_bound(segment_begin, segment_end, high);
                if (it == segment_end || *it != high) {
                    throw std::runtime_error("internal normal-equation pattern error");
                }
                const int h_position =
                    static_cast<int>(it - core_row_ind_.begin());
                contributions_.push_back({
                    static_cast<std::uint32_t>(h_position),
                    static_cast<std::uint32_t>(t),
                    static_cast<std::uint32_t>(u),
                });
            }
        }
        plan_offset_.push_back(static_cast<int>(contributions_.size()));
    }
}

void SparseNewtonSolver::assembleCore(const std::vector<double>& scale) {
    std::fill(core_values_.begin(), core_values_.end(), 0.0);
    const auto& csc_ptr = a_.colPtr();
    const auto& csc_value = a_.colValues();

    for (std::size_t plan = 0; plan < plan_column_.size(); ++plan) {
        const int col = plan_column_[plan];
        const double diagonal_scale = scale[col];
        const int csc_begin = csc_ptr[col];
        const int record_begin = plan_offset_[plan];
        const int record_end = plan_offset_[plan + 1];
        for (int r = record_begin; r < record_end; ++r) {
            const Contribution& contribution = contributions_[r];
            const double v1 = csc_value[csc_begin + contribution.first_local];
            const double v2 = csc_value[csc_begin + contribution.second_local];
            core_values_[contribution.h_position] +=
                diagonal_scale * v1 * v2;
        }
    }
}

void SparseNewtonSolver::computeRowScale(const std::vector<double>& scale,
                                        std::vector<double>& row_scale) const {
    row_scale.assign(m_, 1.0);
    for (int row = 0; row < m_; ++row) {
        const int diagonal_position = core_col_ptr_[row];
        if (diagonal_position < core_col_ptr_[row + 1] &&
            core_row_ind_[diagonal_position] == row) {
            const double diagonal = core_values_[diagonal_position];
            if (std::isfinite(diagonal) && diagonal > 0.0) {
                row_scale[row] = 1.0 / std::sqrt(diagonal);
            }
        }
    }
    (void)scale;
}

void SparseNewtonSolver::buildScaledDense(const std::vector<double>& scale,
                                         const std::vector<double>& row_scale) {
    const int k = static_cast<int>(dense_cols_.size());
    u_scaled_.assign(static_cast<std::size_t>(k) * m_, 0.0);
    const auto& csc_ptr = a_.colPtr();
    const auto& csc_row = a_.rowInd();
    const auto& csc_value = a_.colValues();

    for (int d = 0; d < k; ++d) {
        const int col = dense_cols_[d];
        const double root_scale = std::sqrt(scale[col]);
        const int begin = csc_ptr[col];
        const int end = csc_ptr[col + 1];
        for (int p = begin; p < end; ++p) {
            const int row = csc_row[p];
            u_scaled_[static_cast<std::size_t>(d) * m_ + row] =
                csc_value[p] * root_scale * row_scale[row];
        }
    }
    scaled_core_values_.resize(core_values_.size());
    for (int col = 0; col < m_; ++col) {
        const double left_scale = row_scale[col];
        for (int p = core_col_ptr_[col]; p < core_col_ptr_[col + 1]; ++p) {
            const int row = core_row_ind_[p];
            scaled_core_values_[p] =
                core_values_[p] * left_scale * row_scale[row];
        }
    }
}

std::vector<double> SparseNewtonSolver::normalMatrixVector(
    const std::vector<double>& scale, const std::vector<double>& y) const {
    if (static_cast<int>(scale.size()) != n_ || static_cast<int>(y.size()) != m_) {
        throw std::invalid_argument("normalMatrixVector dimension mismatch");
    }
    std::vector<double> result(m_, 0.0);
    for (int col = 0; col < m_; ++col) {
        for (int p = core_col_ptr_[col]; p < core_col_ptr_[col + 1]; ++p) {
            const int row = core_row_ind_[p];
            const double value = core_values_[p];
            result[row] += value * y[col];
            if (row != col) result[col] += value * y[row];
        }
    }

    const auto& csc_ptr = a_.colPtr();
    const auto& csc_row = a_.rowInd();
    const auto& csc_value = a_.colValues();
    for (int dense_index = 0; dense_index < static_cast<int>(dense_cols_.size());
         ++dense_index) {
        const int col = dense_cols_[dense_index];
        const double d = scale[col];
        double ata_y = 0.0;
        const int begin = csc_ptr[col];
        const int end = csc_ptr[col + 1];
        for (int p = begin; p < end; ++p) {
            ata_y += csc_value[p] * y[csc_row[p]];
        }
        for (int p = begin; p < end; ++p) {
            result[csc_row[p]] += csc_value[p] * d * ata_y;
        }
    }
    return result;
}

bool SparseNewtonSolver::solve(const std::vector<double>& scale,
                               const std::vector<double>& rhs,
                               std::vector<double>& solution,
                               NewtonSolveDiagnostics& diag) {
    const double total_start = nowSeconds();
    diag = NewtonSolveDiagnostics{};
    diag.constraint_rows = m_;
    diag.variable_cols = n_;
    diag.dense_column_count = static_cast<int>(dense_cols_.size());
    diag.core_nnz = static_cast<long long>(core_row_ind_.size());
    diag.contribution_records = static_cast<long long>(contributions_.size());
    diag.pattern_seconds = setup_seconds_;

    if (static_cast<int>(scale.size()) != n_ || static_cast<int>(rhs.size()) != m_) {
        diag.status = FactorStatus::NumericalFailure;
        diag.message = "Newton system dimension mismatch";
        return false;
    }
    for (double d : scale) {
        if (!std::isfinite(d) || d <= 0.0) {
            diag.status = FactorStatus::NumericalFailure;
            diag.message = "reduced diagonal scale must be finite and positive";
            return false;
        }
    }
    for (double b : rhs) {
        if (!std::isfinite(b)) {
            diag.status = FactorStatus::NumericalFailure;
            diag.message = "right-hand side contains non-finite values";
            return false;
        }
    }

    const double assembly_start = nowSeconds();
    assembleCore(scale);
    std::vector<double> row_scale;
    computeRowScale(scale, row_scale);
    buildScaledDense(scale, row_scale);
    diag.assembly_seconds = nowSeconds() - assembly_start;

    FactorDiagnostics factor_diag;
    const FactorStatus factor_status =
        chol_->factorize(scaled_core_values_, options_.pivot_tolerance, factor_diag);
    diag.factor_seconds = factor_diag.numeric_seconds;
    diag.factor_nnz = factor_diag.factor_nnz;
    diag.minimum_pivot = factor_diag.minimum_pivot;
    diag.regularized_pivots = factor_diag.regularized_pivots;
    if (factor_status != FactorStatus::Ok) {
        diag.status = factor_status;
        diag.singular_row = factor_diag.singular_node;
        diag.message = factor_status == FactorStatus::StructurallySingular
                            ? "sparse normal matrix has a zero/non-positive elimination pivot"
                            : "sparse factorization failed";
        diag.total_seconds = nowSeconds() - total_start;
        return false;
    }

    const double woodbury_start = nowSeconds();
    const int k = static_cast<int>(dense_cols_.size());
    w_scaled_.assign(static_cast<std::size_t>(k) * m_, 0.0);
    for (int d = 0; d < k; ++d) {
        chol_->solve(u_scaled_.data() + static_cast<std::size_t>(d) * m_,
                     w_scaled_.data() + static_cast<std::size_t>(d) * m_);
    }

    std::vector<double> gram_lu;
    std::vector<int> gram_ipiv;
    if (k > 0) {
        gram_lu.assign(static_cast<std::size_t>(k) * k, 0.0);
        for (int a = 0; a < k; ++a) {
            gram_lu[static_cast<std::size_t>(a) * k + a] = 1.0;
            for (int b = 0; b < k; ++b) {
                double inner = 0.0;
                const double* u_a = u_scaled_.data() + static_cast<std::size_t>(a) * m_;
                const double* w_b = w_scaled_.data() + static_cast<std::size_t>(b) * m_;
                for (int i = 0; i < m_; ++i) inner += u_a[i] * w_b[i];
                gram_lu[static_cast<std::size_t>(a) * k + b] += inner;
            }
        }
        double gram_scale = 1.0;
        for (double value : gram_lu) gram_scale = std::max(gram_scale, std::abs(value));
        const FactorStatus gram_status =
            factorDenseMatrix(gram_lu, gram_ipiv, k, 1.0e-14 * gram_scale);
        if (gram_status != FactorStatus::Ok) {
            diag.status = FactorStatus::StructurallySingular;
            diag.singular_column = dense_cols_[0];
            diag.message = "dense-column Woodbury Gram matrix is singular";
            diag.total_seconds = nowSeconds() - total_start;
            return false;
        }
    }

    std::vector<double> scaled_rhs(m_);
    double rhs_scale_norm = 0.0;
    for (int i = 0; i < m_; ++i) {
        scaled_rhs[i] = rhs[i] * row_scale[i];
        rhs_scale_norm = std::max(rhs_scale_norm, std::abs(scaled_rhs[i]));
    }

    std::vector<double> q(m_), z(m_), alpha(k);
    auto woodburySolveScaled = [&](const std::vector<double>& rb,
                                   std::vector<double>& result_z) {
        chol_->solve(rb.data(), q.data());
        if (k == 0) {
            result_z = q;
            return;
        }
        std::vector<double> t(k, 0.0);
        for (int d = 0; d < k; ++d) {
            const double* u_d = u_scaled_.data() + static_cast<std::size_t>(d) * m_;
            for (int i = 0; i < m_; ++i) t[d] += u_d[i] * q[i];
        }
        alpha = t;
        solveDenseFactorized(gram_lu, gram_ipiv, k, alpha);
        result_z.resize(m_);
        for (int i = 0; i < m_; ++i) {
            double value = q[i];
            for (int d = 0; d < k; ++d) {
                value -= w_scaled_[static_cast<std::size_t>(d) * m_ + i] * alpha[d];
            }
            result_z[i] = value;
        }
    };

    woodburySolveScaled(scaled_rhs, z);
    solution.resize(m_);
    for (int i = 0; i < m_; ++i) solution[i] = row_scale[i] * z[i];

    // Iterative refinement against the unscaled original normal equations.
    // Keep the best candidate so a correction that worsens a severely scaled
    // factorization cannot diverge.
    const double rhs_inf = vectorNormInf(rhs);
    auto residualMetrics = [&](const std::vector<double>& candidate) {
        const std::vector<double> h_y = normalMatrixVector(scale, candidate);
        double residual_inf = 0.0;
        for (int i = 0; i < m_; ++i) {
            residual_inf = std::max(residual_inf, std::abs(rhs[i] - h_y[i]));
        }
        return std::pair<double, double>{residual_inf,
                                         residual_inf / std::max(1.0, rhs_inf)};
    };

    auto [current_residual, current_relative] = residualMetrics(solution);
    diag.residual_inf = current_residual;
    diag.relative_residual = current_relative;
    diag.refinement_steps = 0;

    for (int refinement = 0; refinement < options_.iterative_refinements; ++refinement) {
        if (current_relative <= options_.refinement_residual_tolerance) break;

        const std::vector<double> h_y = normalMatrixVector(scale, solution);
        std::vector<double> residual(m_), scaled_residual(m_), correction_z;
        std::vector<double> correction_y(m_);
        for (int i = 0; i < m_; ++i) {
            residual[i] = rhs[i] - h_y[i];
            scaled_residual[i] = residual[i] * row_scale[i];
        }
        woodburySolveScaled(scaled_residual, correction_z);
        for (int i = 0; i < m_; ++i) {
            correction_y[i] = row_scale[i] * correction_z[i];
        }

        std::vector<double> candidate = solution;
        for (int i = 0; i < m_; ++i) candidate[i] += correction_y[i];
        const auto [candidate_residual, candidate_relative] = residualMetrics(candidate);
        diag.refinement_steps = refinement + 1;
        if (!std::isfinite(candidate_relative) || candidate_relative >= current_relative) {
            break;
        }
        solution.swap(candidate);
        current_residual = candidate_residual;
        current_relative = candidate_relative;
        diag.residual_inf = current_residual;
        diag.relative_residual = current_relative;
        if (current_relative <= options_.refinement_residual_tolerance) break;
    }

    diag.woodbury_seconds = nowSeconds() - woodbury_start;
    diag.total_seconds = nowSeconds() - total_start;

    if (!std::isfinite(diag.relative_residual) ||
        diag.relative_residual > options_.failure_relative_tolerance) {
        diag.status = FactorStatus::NumericalFailure;
        diag.message = "Newton solve residual did not reach the requested tolerance";
        return false;
    }
    return true;
}

}  // namespace slp
