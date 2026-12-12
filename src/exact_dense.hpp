#ifndef SYMRA_EXACT_DENSE_HPP
#define SYMRA_EXACT_DENSE_HPP

#include "symra/solver.hpp"

namespace symra::detail {

// Independent dense exact RREF implementation.  It is deliberately simple and
// is used as a correctness oracle and as a last-resort fallback for small
// systems.
SolveResult solve_dense_exact(const SparseMatrix& matrix,
                              const SparseVector& rhs);

} // namespace symra::detail

#endif
