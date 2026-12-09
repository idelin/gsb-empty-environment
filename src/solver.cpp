#include "gsb/generalized_eigensolver.hpp"

#include "certify.hpp"
#include "sparse.hpp"
#include "sparse_solver.hpp"

#include <algorithm>

namespace gsb {

SolveResult solve_smallest_generalized(const SparseMatrix& stiffness,
                                     const SparseMatrix& mass,
                                     const SolverOptions& options) {
    auto canonical_k = detail::canonicalize(stiffness, "stiffness");
    auto canonical_m = detail::canonicalize(mass, "mass");
    detail::validate_common(stiffness, mass, options);
    detail::check_symmetry(canonical_k, "stiffness",
                           options.symmetry_relative_tolerance);
    detail::check_symmetry(canonical_m, "mass",
                           options.symmetry_relative_tolerance);

    if (!detail::mass_is_positive_definite(canonical_m)) {
        throw SolverError(ErrorCode::NonPositiveDefiniteMass,
                          "mass matrix must be symmetric positive definite");
    }

    SolverOptions effective = options;
    effective.requested_eigenpairs =
        std::clamp(options.requested_eigenpairs, 1, canonical_k.n);

    if (canonical_k.n <= 1024) {
        return detail::solve_dense(canonical_k, canonical_m, effective);
    }
    return detail::solve_sparse(canonical_k, canonical_m, effective);
}

SolveResult solve_smallest_generalized(const SparseMatrix& stiffness,
                                     const SparseMatrix& mass,
                                     int requested_eigenpairs,
                                     const SolverOptions& options) {
    SolverOptions adjusted = options;
    adjusted.requested_eigenpairs = requested_eigenpairs;
    return solve_smallest_generalized(stiffness, mass, adjusted);
}

}  // namespace gsb
