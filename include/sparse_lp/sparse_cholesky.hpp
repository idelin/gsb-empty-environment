#pragma once

#include <cstdint>
#include <vector>

namespace slp {

enum class FactorStatus {
    Ok,
    StructurallySingular,
    NumericalFailure
};

struct FactorDiagnostics {
    FactorStatus status = FactorStatus::Ok;
    int singular_node = -1;
    double pivot = 0.0;
    double minimum_pivot = 0.0;
    int regularized_pivots = 0;
    long long factor_nnz = 0;
    double symbolic_seconds = 0.0;
    double numeric_seconds = 0.0;
};

// Left-looking sparse Cholesky H = L L^T for a symmetric positive
// (possibly strongly scaled) matrix.  The symbolic pattern is built once for
// a fixed sparsity pattern; numeric factorizations reuse it across Newton
// iterations.  H is supplied as a lower-triangular CSC pattern whose value
// positions are addressed by PermutedEdge::h_position.
class SparseCholesky {
public:
    struct PermutedEdge {
        int new_row;
        int h_position;
    };

    SparseCholesky(int n, const std::vector<int>& h_col_ptr,
                   const std::vector<int>& h_row_ind,
                   std::vector<int> permutation);

    void analyze(double& symbolic_seconds);
    FactorStatus factorize(const std::vector<double>& h_values,
                           double pivot_tolerance, FactorDiagnostics& diag);
    void solve(const double* rhs, double* solution) const;

    int n() const noexcept { return n_; }
    const std::vector<int>& permutation() const noexcept { return perm_; }
    const std::vector<double>& diagonal() const noexcept { return diagonal_; }
    void setRegularization(double value) { regularization_ = value; }
    long long factorNnz() const noexcept { return factor_nnz_; }
    const std::vector<int>& factorColPtr() const noexcept { return l_col_ptr_; }
    const std::vector<int>& factorRowInd() const noexcept { return l_row_ind_; }
    const std::vector<double>& factorValues() const noexcept { return l_value_; }

private:
    int n_;
    const std::vector<int>& h_col_ptr_;
    const std::vector<int>& h_row_ind_;
    std::vector<int> perm_;
    std::vector<int> inv_perm_;

    std::vector<int> perm_adj_ptr_;
    std::vector<int> perm_adj_row_;
    std::vector<int> perm_adj_hpos_;

    std::vector<int> l_col_ptr_;
    std::vector<int> l_row_ind_;
    std::vector<double> l_value_;

    // Row-wise view of L, used by forward substitution and by the left-looking
    // column update to enumerate earlier columns k with L[j,k] != 0.
    std::vector<int> l_row_ptr_;
    std::vector<int> l_row_col_;
    std::vector<int> l_row_csc_pos_;
    std::vector<double> diagonal_;

    std::vector<double> work_;
    std::vector<int> seen_;
    long long factor_nnz_ = 0;
    double regularization_ = 0.0;
};

}  // namespace slp
