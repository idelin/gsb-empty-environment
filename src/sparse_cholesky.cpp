#include "sparse_lp/sparse_cholesky.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace slp {

SparseCholesky::SparseCholesky(int n, const std::vector<int>& h_col_ptr,
                               const std::vector<int>& h_row_ind,
                               std::vector<int> permutation)
    : n_(n),
      h_col_ptr_(h_col_ptr),
      h_row_ind_(h_row_ind),
      perm_(std::move(permutation)) {
    if (static_cast<int>(perm_.size()) != n_) {
        throw std::invalid_argument("Cholesky permutation has wrong length");
    }
    inv_perm_.resize(n_);
    std::vector<unsigned char> perm_seen(n_, 0);
    for (int new_index = 0; new_index < n_; ++new_index) {
        const int old_index = perm_[new_index];
        if (old_index < 0 || old_index >= n_) {
            throw std::invalid_argument("Cholesky permutation index out of range");
        }
        if (perm_seen[old_index]) {
            throw std::invalid_argument("Cholesky permutation contains duplicate indices");
        }
        perm_seen[old_index] = 1;
        inv_perm_[old_index] = new_index;
    }
    if (std::count(perm_seen.begin(), perm_seen.end(), 0) != 0) {
        throw std::invalid_argument("Cholesky permutation is not a bijection");
    }
}

void SparseCholesky::analyze(double& symbolic_seconds) {
    const auto start = std::chrono::steady_clock::now();

    perm_adj_ptr_.assign(static_cast<std::size_t>(n_) + 1, 0);
    const int h_nnz = static_cast<int>(h_row_ind_.size());
    for (int col = 0; col < n_; ++col) {
        for (int p = h_col_ptr_[col]; p < h_col_ptr_[col + 1]; ++p) {
            const int row = h_row_ind_[p];
            const int pc = inv_perm_[col];
            const int pr = inv_perm_[row];
            ++perm_adj_ptr_[static_cast<std::size_t>(pc) + 1];
            if (pc != pr) {
                ++perm_adj_ptr_[static_cast<std::size_t>(pr) + 1];
            }
        }
    }
    for (int i = 0; i < n_; ++i) {
        perm_adj_ptr_[i + 1] += perm_adj_ptr_[i];
    }

    int directed_edges = perm_adj_ptr_[n_];
    perm_adj_row_.resize(directed_edges);
    perm_adj_hpos_.resize(directed_edges);
    std::vector<int> cursor = perm_adj_ptr_;

    for (int col = 0; col < n_; ++col) {
        for (int p = h_col_ptr_[col]; p < h_col_ptr_[col + 1]; ++p) {
            const int row = h_row_ind_[p];
            const int pc = inv_perm_[col];
            const int pr = inv_perm_[row];
            int q = cursor[pc]++;
            perm_adj_row_[q] = pr;
            perm_adj_hpos_[q] = p;
            if (pc != pr) {
                q = cursor[pr]++;
                perm_adj_row_[q] = pc;
                perm_adj_hpos_[q] = p;
            }
        }
    }

    l_col_ptr_.assign(static_cast<std::size_t>(n_) + 1, 0);
    l_row_ind_.reserve(static_cast<std::size_t>(h_nnz) * 2 + n_);
    std::vector<std::vector<int>> prior_columns(n_);
    std::vector<int> mark(n_, 0);

    for (int j = 0; j < n_; ++j) {
        const int stamp = j + 1;
        std::vector<int> rows;
        rows.reserve(perm_adj_ptr_[j + 1] - perm_adj_ptr_[j] + 1);

        for (int p = perm_adj_ptr_[j]; p < perm_adj_ptr_[j + 1]; ++p) {
            const int i = perm_adj_row_[p];
            if (i >= j && mark[i] != stamp) {
                mark[i] = stamp;
                rows.push_back(i);
            }
        }

        for (int k : prior_columns[j]) {
            for (int p = l_col_ptr_[k]; p < l_col_ptr_[k + 1]; ++p) {
                const int i = l_row_ind_[p];
                if (i >= j && mark[i] != stamp) {
                    mark[i] = stamp;
                    rows.push_back(i);
                }
            }
        }

        std::sort(rows.begin(), rows.end());
        rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
        if (rows.empty() || rows.front() != j) {
            // Every symmetric diagonal is inserted by the normal builder, but
            // keep the factorization robust for an explicitly empty node.
            rows.insert(rows.begin(), j);
        }

        for (int i : rows) {
            l_row_ind_.push_back(i);
            if (i > j) prior_columns[i].push_back(j);
        }
        l_col_ptr_[j + 1] = static_cast<int>(l_row_ind_.size());
    }

    factor_nnz_ = static_cast<long long>(l_row_ind_.size());
    l_value_.assign(l_row_ind_.size(), 0.0);
    diagonal_.assign(n_, 0.0);
    work_.assign(n_, 0.0);
    seen_.assign(n_, 0);

    l_row_ptr_.assign(static_cast<std::size_t>(n_) + 1, 0);
    for (int row : l_row_ind_) {
        ++l_row_ptr_[static_cast<std::size_t>(row) + 1];
    }
    for (int i = 0; i < n_; ++i) {
        l_row_ptr_[i + 1] += l_row_ptr_[i];
    }

    l_row_col_.resize(l_row_ind_.size());
    l_row_csc_pos_.resize(l_row_ind_.size());
    std::vector<int> row_cursor = l_row_ptr_;
    for (int col = 0; col < n_; ++col) {
        for (int p = l_col_ptr_[col]; p < l_col_ptr_[col + 1]; ++p) {
            const int row = l_row_ind_[p];
            const int q = row_cursor[row]++;
            l_row_col_[q] = col;
            l_row_csc_pos_[q] = p;
        }
    }

    // Symbolic working storage is no longer needed.
    std::vector<std::vector<int>>().swap(prior_columns);

    const auto end = std::chrono::steady_clock::now();
    symbolic_seconds = std::chrono::duration<double>(end - start).count();
}

FactorStatus SparseCholesky::factorize(const std::vector<double>& h_values,
                                       double pivot_tolerance,
                                       FactorDiagnostics& diag) {
    const auto start = std::chrono::steady_clock::now();
    diag.status = FactorStatus::Ok;
    diag.singular_node = -1;
    diag.pivot = 0.0;
    diag.minimum_pivot = std::numeric_limits<double>::infinity();
    diag.factor_nnz = factor_nnz_;

    std::fill(seen_.begin(), seen_.end(), 0);

    for (int j = 0; j < n_; ++j) {
        const int stamp = j + 1;

        for (int p = perm_adj_ptr_[j]; p < perm_adj_ptr_[j + 1]; ++p) {
            const int i = perm_adj_row_[p];
            const int hpos = perm_adj_hpos_[p];
            if (hpos < 0 || hpos >= static_cast<int>(h_values.size())) {
                diag.status = FactorStatus::NumericalFailure;
                diag.singular_node = perm_[j];
                return diag.status;
            }
            work_[i] = h_values[hpos];
            seen_[i] = stamp;
        }

        for (int q = l_row_ptr_[j]; q < l_row_ptr_[j + 1]; ++q) {
            const int k = l_row_col_[q];
            if (k == j) continue;  // diagonal entry of row j
            const int pjk = l_row_csc_pos_[q];
            const double ljk = l_value_[pjk];

            for (int p = l_col_ptr_[k]; p < l_col_ptr_[k + 1]; ++p) {
                const int i = l_row_ind_[p];
                if (i < j) continue;
                if (seen_[i] != stamp) {
                    seen_[i] = stamp;
                    work_[i] = 0.0;
                }
                work_[i] -= l_value_[p] * ljk;
            }
        }

        const int diagonal_position = l_col_ptr_[j];
        const double pivot = work_[j];
        diag.minimum_pivot = std::min(diag.minimum_pivot, std::abs(pivot));

        double effective_pivot = pivot;
        if (!std::isfinite(effective_pivot)) {
            diag.status = FactorStatus::StructurallySingular;
            diag.singular_node = perm_[j];
            diag.pivot = pivot;
            const auto end = std::chrono::steady_clock::now();
            diag.numeric_seconds = std::chrono::duration<double>(end - start).count();
            return diag.status;
        }

        if (effective_pivot <= pivot_tolerance) {
            if (regularization_ > 0.0 && std::isfinite(regularization_) &&
                regularization_ > 0.0) {
                effective_pivot = std::max(effective_pivot, regularization_);
                work_[j] = effective_pivot;
                ++diag.regularized_pivots;
            } else {
                diag.status = FactorStatus::StructurallySingular;
                diag.singular_node = perm_[j];
                diag.pivot = pivot;
                const auto end = std::chrono::steady_clock::now();
                diag.numeric_seconds = std::chrono::duration<double>(end - start).count();
                return diag.status;
            }
        }
        if (effective_pivot <= 0.0) {
            diag.status = FactorStatus::StructurallySingular;
            diag.singular_node = perm_[j];
            diag.pivot = pivot;
            const auto end = std::chrono::steady_clock::now();
            diag.numeric_seconds = std::chrono::duration<double>(end - start).count();
            return diag.status;
        }

        const double sqrt_pivot = std::sqrt(effective_pivot);
        l_value_[diagonal_position] = sqrt_pivot;
        diagonal_[j] = sqrt_pivot;

        for (int p = l_col_ptr_[j] + 1; p < l_col_ptr_[j + 1]; ++p) {
            const int i = l_row_ind_[p];
            l_value_[p] = work_[i] / sqrt_pivot;
        }
    }

    const auto end = std::chrono::steady_clock::now();
    diag.numeric_seconds = std::chrono::duration<double>(end - start).count();
    return FactorStatus::Ok;
}

void SparseCholesky::solve(const double* rhs, double* solution) const {
    std::vector<double> permuted_rhs(n_);
    std::vector<double> permuted_solution(n_);
    for (int j = 0; j < n_; ++j) {
        permuted_rhs[j] = rhs[perm_[j]];
    }

    std::vector<double> forward(n_);
    for (int i = 0; i < n_; ++i) {
        double value = permuted_rhs[i];
        for (int q = l_row_ptr_[i]; q < l_row_ptr_[i + 1]; ++q) {
            const int k = l_row_col_[q];
            if (k == i) continue;
            value -= l_value_[l_row_csc_pos_[q]] * forward[k];
        }
        forward[i] = value / diagonal_[i];
    }

    for (int i = n_ - 1; i >= 0; --i) {
        double value = forward[i];
        for (int p = l_col_ptr_[i] + 1; p < l_col_ptr_[i + 1]; ++p) {
            const int k = l_row_ind_[p];
            value -= l_value_[p] * permuted_solution[k];
        }
        permuted_solution[i] = value / diagonal_[i];
    }

    for (int j = 0; j < n_; ++j) {
        solution[perm_[j]] = permuted_solution[j];
    }
}

}  // namespace slp
