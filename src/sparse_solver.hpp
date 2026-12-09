#pragma once

#include "gsb/generalized_eigensolver.hpp"
#include "sparse.hpp"

namespace gsb::detail {

SolveResult solve_sparse(const CanonicalSparse& stiffness,
                         const CanonicalSparse& mass,
                         const SolverOptions& options);

SolveResult solve_dense(const CanonicalSparse& stiffness,
                         const CanonicalSparse& mass,
                         const SolverOptions& options);

}  // namespace gsb::detail
