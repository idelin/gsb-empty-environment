#ifndef GSEIGS_DENSE_LINALG_HPP
#define GSEIGS_DENSE_LINALG_HPP

#include "gseigs/gseigs.hpp"

#include <cstddef>
#include <vector>

namespace gseigs::detail {

// Row-major dense complex matrix helpers.  These routines are only used for
// the small projected eigenproblems and therefore deliberately avoid any
// dense n-by-n allocation for the original sparse pencil.
bool dense_eigenvalues(std::vector<Complex> matrix, std::size_t n,
                       std::vector<Complex>& eigenvalues);

bool dense_right_eigenvector(const std::vector<Complex>& matrix, std::size_t n,
                             Complex eigenvalue, std::size_t seed,
                             std::vector<Complex>& vector);

bool dense_left_eigenvector(const std::vector<Complex>& matrix, std::size_t n,
                            Complex eigenvalue, std::size_t seed,
                            std::vector<Complex>& vector);

void normalize_phase(std::vector<Complex>& vector);

}  // namespace gseigs::detail

#endif
