#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace lpsens {
namespace detail {

// Unsymmetric sparse LU with partial pivoting.
//
// The factorization computes P * B = L * U.  Row labels are kept in their
// original coordinate system while pivot ordering is described by pos/prow.
// L is stored by columns (column j is unit-diagonal, stored entries are the
// multipliers below the diagonal).  U is stored by columns; every column
// contains the entries on or above the diagonal.
class SparseLU {
public:
    using Index = std::int32_t;

    SparseLU() = default;

    // B is in CSC form, square, with row/column indices in [0, n).
    bool factorize(Index n,
                   const std::vector<Index>& bp,
                   const std::vector<Index>& bi,
                   const std::vector<double>& bx,
                   double pivot_tolerance,
                   std::string* error = nullptr);

    Index size() const noexcept { return n_; }

    // Solves B x = rhs. rhs and x use original row coordinates.
    void solve_primal(const std::vector<double>& rhs,
                      std::vector<double>& x) const;

    // Solves B^T y = rhs. rhs is indexed by basis position (column of B),
    // y uses original row coordinates.
    void solve_transpose(const std::vector<double>& rhs,
                         std::vector<double>& y) const;

    // Sparse unit-RHS solves used by sensitivity analysis.  These methods
    // only touch the structural reach of the right-hand side and therefore
    // exploit a sparse basis inverse.  The returned solution storage is
    // owned by SparseLU and remains valid until the next call.
    //
    // Solves B v = e_row.  Returns values in basis/pivot coordinates and a
    // list of pivot positions with nonzero entries.
    void solve_primal_unit(Index original_row,
                           const std::vector<double>*& values,
                           const std::vector<Index>*& support) const;

    // Solves B v = rhs where rhs is supplied as a sparse vector in original
     // row coordinates.  Values are returned in basis-variable coordinates.
    void solve_primal_sparse(const std::vector<Index>& rhs_rows,
                             const std::vector<double>& rhs_values,
                             const std::vector<double>*& values,
                             const std::vector<Index>*& support) const;

    // Solves B^T z = e_basis_pos.  Returns values in original row
    // coordinates and a list of original rows with nonzero entries.
    void solve_transpose_unit(Index basis_position,
                              const std::vector<double>*& values,
                              const std::vector<Index>*& support) const;

    // L/U accessors used by sparse unit solves and diagnostics.
    Index n() const noexcept { return n_; }
    const std::vector<Index>& l_col_ptr() const noexcept { return lp_; }
    const std::vector<Index>& l_row() const noexcept { return li_; }
    const std::vector<double>& l_value() const noexcept { return lx_; }
    const std::vector<Index>& u_col_ptr() const noexcept { return up_; }
    const std::vector<Index>& u_row() const noexcept { return urow_; }
    const std::vector<Index>& u_col() const noexcept { return ucol_; }
    const std::vector<double>& u_value() const noexcept { return uval_; }
    const std::vector<Index>& u_row_ptr() const noexcept { return urowptr_; }
    const std::vector<Index>& u_row_entry() const noexcept { return uent_; }
    const std::vector<double>& u_diag() const noexcept { return udiag_; }
    const std::vector<Index>& pivot_row() const noexcept { return prow_; }
    const std::vector<Index>& position() const noexcept { return pos_; }

    bool has_nan_or_inf() const noexcept { return nonfinite_; }

    std::size_t l_nnz() const noexcept { return li_.size(); }
    std::size_t u_nnz() const noexcept { return urow_.size(); }

private:
    struct StackFrame {
        Index col;
        Index edge;
    };

    Index n_ = 0;
    bool nonfinite_ = false;

    // Basis matrix in CSC, kept for residual evaluation.
    std::vector<Index> bp_;
    std::vector<Index> bi_;
    std::vector<double> bx_;

    std::vector<Index> prow_;  // pivot position -> original row
    std::vector<Index> pos_;   // original row -> current pivot position
    std::vector<Index> pinv_;  // original row -> pivot position, or -1

    std::vector<Index> lp_;    // L column pointers, size n+1
    std::vector<Index> li_;    // original row index
    std::vector<double> lx_;
    std::vector<Index> lcol_;      // column of each L entry
    std::vector<Index> lnextrow_;  // next L entry with the same original row
    std::vector<Index> lrowhead_;  // original row -> linked list of L entries

    std::vector<Index> up_;    // U column pointers, size n+1
    std::vector<Index> urow_;  // pivot position of the row
    std::vector<Index> ucol_;  // U column of each entry
    std::vector<double> uval_;
    std::vector<Index> urowptr_; // U row pointers, size n+1
    std::vector<Index> uent_;    // U entry indices ordered by row
    std::vector<double> udiag_;

    mutable std::vector<double> work_;
    mutable std::vector<double> sol_;
    mutable std::vector<double> tmp_;
    mutable std::vector<double> su_;
    mutable std::vector<double> sv_;
    mutable std::vector<Index> support_values_;
    mutable std::vector<Index> clear_u_;
    mutable std::vector<Index> clear_v_;
    mutable std::vector<int> smark_;
    mutable std::vector<int> svis_;
    mutable unsigned int sstamp_ = 0;
};

}  // namespace detail
}  // namespace lpsens

