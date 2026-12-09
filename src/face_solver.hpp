// Backend-independent sparse face solver interface used by the active-set
// iteration.  Implementations wrap either the built-in LDL engine or the
// Apple Accelerate sparse solver.
#pragma once

#include "sparse_core.hpp"

#include <vector>

namespace boxqp::core {

class FaceSolver {
public:
  virtual ~FaceSolver() = default;
  virtual bool factor(const CscMatrix& a, bool& indefinite) = 0;
  virtual void solve(const double* b, double* x) = 0;
  virtual double refine(const CscMatrix& a, const double* rhs,
                       std::vector<double>& z, int passes, double rel_tol) = 0;
};

} // namespace boxqp::core
