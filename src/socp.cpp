#include "gsb/socp.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <vecLib/Sparse/Solve.h>
#define GSB_SOCP_HAVE_ACCELERATE 1
#endif

namespace gsb::socp {

namespace {

using Real = double;
constexpr Real kSqrtHalf = 0.70710678118654752440084436210484903928483593768847L;

bool finite_value(double value) noexcept { return std::isfinite(value); }

double dot_span(std::span<const double> a, std::span<const double> b) {
  double sum = 0.0;
  for (std::size_t i = 0; i < a.size(); ++i) sum += a[i] * b[i];
  return sum;
}

double inf_norm(std::span<const double> v) {
  double result = 0.0;
  for (double x : v) result = std::max(result, std::abs(x));
  return result;
}

bool valid_cone_kind(ConeKind kind) noexcept {
  return kind == ConeKind::Lorentz || kind == ConeKind::RotatedLorentz;
}

double cone_violation_relative(const ConeSpec& cone, const double* value) {
  const int begin = cone.begin;
  const int dim = cone.dimension;
  double t = value[begin];
  double radial_square = 0.0;
  if (cone.kind == ConeKind::Lorentz) {
    for (int k = 1; k < dim; ++k) radial_square += value[begin + k] * value[begin + k];
  } else {
    const double p = value[begin];
    const double q = value[begin + 1];
    t = (p + q) * kSqrtHalf;
    const double s = (p - q) * kSqrtHalf;
    radial_square = s * s;
    for (int k = 2; k < dim; ++k) {
      radial_square += value[begin + k] * value[begin + k];
    }
  }
  const double radial = std::sqrt(std::max(0.0, radial_square));
  const double violation = std::max(0.0, radial - t);
  double scale = 1.0;
  scale = std::max(scale, std::abs(t));
  scale = std::max(scale, radial);
  if (cone.kind == ConeKind::RotatedLorentz) {
    scale = std::max(scale, std::abs(value[begin]));
    scale = std::max(scale, std::abs(value[begin + 1]));
  }
  return violation / scale;
}

double maximum_cone_violation(const Problem& problem, std::span<const double> value) {
  double result = 0.0;
  for (const ConeSpec& cone : problem.cones) {
    result = std::max(result, cone_violation_relative(cone, value.data()));
  }
  return result;
}

bool validate_problem_impl(const Problem& problem, std::string* error) {
  auto fail = [&](const char* message) {
    if (error) *error = message;
    return false;
  };
  if (problem.n <= 0) return fail("problem.n must be positive");
  if (problem.m < 0) return fail("problem.m must be non-negative");
  if (static_cast<int>(problem.c.size()) != problem.n) return fail("c size does not match n");
  if (static_cast<int>(problem.b.size()) != problem.m) return fail("b size does not match m");
  if (problem.A.rows != problem.m || problem.A.cols != problem.n) {
    return fail("A dimensions do not match m and n");
  }
  const SparseMatrix& a = problem.A;
  if (a.row_ptr.size() != static_cast<std::size_t>(problem.m + 1)) {
    return fail("A.row_ptr must have m+1 entries");
  }
  if (a.row_ptr[0] != 0) return fail("A.row_ptr[0] must be zero");
  if (a.row_ptr.back() != static_cast<int>(a.value.size()) ||
      a.row_ptr.back() != static_cast<int>(a.col_index.size())) {
    return fail("A sparse arrays have inconsistent nnz");
  }
  for (int row = 0; row < problem.m; ++row) {
    const int first = a.row_ptr[row];
    const int last = a.row_ptr[row + 1];
    if (first < 0 || last < first || last > static_cast<int>(a.value.size())) {
      return fail("A row pointer is out of range");
    }
    for (int k = first; k < last; ++k) {
      const int col = a.col_index[k];
      if (col < 0 || col >= problem.n) return fail("A column index is out of range");
      if (!finite_value(a.value[k])) return fail("A contains a non-finite coefficient");
    }
  }
  for (double v : problem.c) if (!finite_value(v)) return fail("c contains a non-finite value");
  for (double v : problem.b) if (!finite_value(v)) return fail("b contains a non-finite value");
  if (problem.cones.empty()) return fail("at least one cone block is required");
  int expected_begin = 0;
  for (const ConeSpec& cone : problem.cones) {
    if (!valid_cone_kind(cone.kind)) return fail("unknown cone kind");
    if (cone.dimension < 2) return fail("cone dimension must be at least two");
    if (cone.begin != expected_begin) {
      return fail("cone blocks must be contiguous, ordered, and must not overlap or leave gaps");
    }
    if (cone.dimension > problem.n - cone.begin) {
      return fail("cone dimension extends beyond n");
    }
    expected_begin += cone.dimension;
  }
  if (expected_begin != problem.n) return fail("cone blocks must partition all variables");
  return true;
}

struct CscMatrix {
  int rows = 0;
  int cols = 0;
  std::vector<int> col_ptr;
  std::vector<int> row_index;
  std::vector<Real> value;
};

struct ConeInfo {
  int begin = 0;
  int dim = 0;
  bool rotated = false;
};

struct PreparedProblem {
  int n = 0;
  int m = 0;
  int active_m = 0;
  std::vector<ConeInfo> cones;
  std::vector<int> cone_of_variable;
  std::vector<int> active_row_to_original;
  std::vector<int> original_row_to_active;
  CscMatrix a;
};

struct Triplet {
  int row;
  int col;
  Real value;
};

bool prepare_problem(const Problem& problem, PreparedProblem& prepared, std::string& error) {
  if (!validate_problem_impl(problem, &error)) return false;
  prepared = PreparedProblem{};
  prepared.n = problem.n;
  prepared.m = problem.m;
  prepared.cones.reserve(problem.cones.size());
  prepared.cone_of_variable.assign(problem.n, -1);
  for (int ci = 0; ci < static_cast<int>(problem.cones.size()); ++ci) {
    const ConeSpec& cone = problem.cones[ci];
    prepared.cones.push_back({cone.begin, cone.dimension,
                             cone.kind == ConeKind::RotatedLorentz});
    for (int j = cone.begin; j < cone.begin + cone.dimension; ++j) {
      prepared.cone_of_variable[j] = ci;
    }
  }

  std::vector<std::vector<std::pair<int, Real>>> normalized_rows(problem.m);
  for (int row = 0; row < problem.m; ++row) {
    const int first = problem.A.row_ptr[row];
    const int last = problem.A.row_ptr[row + 1];
    auto& entries = normalized_rows[row];
    entries.reserve(last - first);
    for (int k = first; k < last; ++k) {
      entries.emplace_back(problem.A.col_index[k],
                           static_cast<Real>(problem.A.value[k]));
    }
    std::sort(entries.begin(), entries.end(),
              [](const auto& lhs, const auto& rhs) { return lhs.first < rhs.first; });
    std::vector<std::pair<int, Real>> merged;
    merged.reserve(entries.size());
    for (const auto& entry : entries) {
      if (!merged.empty() && merged.back().first == entry.first) {
        merged.back().second += entry.second;
        if (!std::isfinite(merged.back().second)) {
          error = "duplicate A coefficients overflow to non-finite value";
          return false;
        }
      } else {
        merged.push_back(entry);
      }
    }
    merged.erase(std::remove_if(merged.begin(), merged.end(),
                                [](const auto& entry) { return entry.second == 0.0; }),
                 merged.end());
    normalized_rows[row] = std::move(merged);
  }

  prepared.original_row_to_active.assign(problem.m, -1);
  for (int row = 0; row < problem.m; ++row) {
    if (!normalized_rows[row].empty()) {
      prepared.original_row_to_active[row] =
          static_cast<int>(prepared.active_row_to_original.size());
      prepared.active_row_to_original.push_back(row);
    }
  }
  prepared.active_m = static_cast<int>(prepared.active_row_to_original.size());

  std::vector<Triplet> trips;
  trips.reserve(static_cast<std::size_t>(problem.A.value.size()) * 2 + 16);
  for (int row = 0; row < problem.m; ++row) {
    const int active_row = prepared.original_row_to_active[row];
    if (active_row < 0) continue;
    const auto& entries = normalized_rows[row];
    std::size_t position = 0;
    for (const ConeInfo& cone : prepared.cones) {
      const int end = cone.begin + cone.dim;
      const std::size_t group_begin = position;
      while (position < entries.size() && entries[position].first < end) ++position;
      if (cone.rotated) {
        Real p_coefficient = 0.0;
        Real q_coefficient = 0.0;
        for (std::size_t k = group_begin; k < position; ++k) {
          const int col = entries[k].first;
          const Real value = entries[k].second;
          if (col == cone.begin) {
            p_coefficient = value;
          } else if (col == cone.begin + 1) {
            q_coefficient = value;
          } else {
            trips.push_back({active_row, col, value});
          }
        }
        const Real t_coefficient = (p_coefficient + q_coefficient) * kSqrtHalf;
        const Real s_coefficient = (p_coefficient - q_coefficient) * kSqrtHalf;
        if (t_coefficient != 0.0) {
          trips.push_back({active_row, cone.begin, t_coefficient});
        }
        if (s_coefficient != 0.0) {
          trips.push_back({active_row, cone.begin + 1, s_coefficient});
        }
      } else {
        for (std::size_t k = group_begin; k < position; ++k) {
          trips.push_back({active_row, entries[k].first, entries[k].second});
        }
      }
    }
  }

  std::sort(trips.begin(), trips.end(), [](const Triplet& lhs, const Triplet& rhs) {
    if (lhs.col != rhs.col) return lhs.col < rhs.col;
    return lhs.row < rhs.row;
  });
  prepared.a.rows = prepared.active_m;
  prepared.a.cols = prepared.n;
  std::vector<int> count(prepared.n, 0);
  for (const Triplet& trip : trips) ++count[trip.col];
  prepared.a.col_ptr.assign(prepared.n + 1, 0);
  for (int col = 0; col < prepared.n; ++col) {
    prepared.a.col_ptr[col + 1] = prepared.a.col_ptr[col] + count[col];
  }
  std::vector<int> cursor = prepared.a.col_ptr;
  prepared.a.row_index.resize(trips.size());
  prepared.a.value.resize(trips.size());
  for (const Triplet& trip : trips) {
    const int position = cursor[trip.col]++;
    prepared.a.row_index[position] = trip.row;
    prepared.a.value[position] = trip.value;
  }
  return true;
}

void transform_objective_to_canonical(const PreparedProblem& prepared,
                                      std::span<const double> c_original,
                                      std::vector<Real>& c_canonical) {
  c_canonical.resize(prepared.n);
  for (const ConeInfo& cone : prepared.cones) {
    const int b = cone.begin;
    const int d = cone.dim;
    if (!cone.rotated) {
      for (int k = 0; k < d; ++k) c_canonical[b + k] = c_original[b + k];
    } else {
      c_canonical[b] = (c_original[b] + c_original[b + 1]) * kSqrtHalf;
      c_canonical[b + 1] = (c_original[b] - c_original[b + 1]) * kSqrtHalf;
      for (int k = 2; k < d; ++k) c_canonical[b + k] = c_original[b + k];
    }
  }
}

Metrics compute_metrics(const Problem& problem, std::span<const double> x,
                       std::span<const double> y, std::span<const double> z,
                       std::span<const double> c, std::span<const double> b,
                       std::vector<double>& ax_work,
                       std::vector<double>& at_y_work,
                       std::vector<double>& column_sum_work) {
  Metrics metrics;
  ax_work.assign(problem.m, 0.0);
  at_y_work.assign(problem.n, 0.0);
  column_sum_work.assign(problem.n, 0.0);
  for (int row = 0; row < problem.m; ++row) {
    double ax_value = 0.0;
    const int first = problem.A.row_ptr[row];
    const int last = problem.A.row_ptr[row + 1];
    for (int k = first; k < last; ++k) {
      const int col = problem.A.col_index[k];
      const double coefficient = problem.A.value[k];
      ax_value += coefficient * x[col];
      at_y_work[col] += coefficient * y[row];
      column_sum_work[col] += std::abs(coefficient);
    }
    ax_work[row] = ax_value;
  }
  double primal_abs = 0.0;
  double b_inf = inf_norm(b);
  double row_inf = 0.0;
  for (int row = 0; row < problem.m; ++row) {
      primal_abs = std::max(primal_abs, std::abs(ax_work[row] - b[row]));
    double row_sum = 0.0;
    for (int k = problem.A.row_ptr[row]; k < problem.A.row_ptr[row + 1]; ++k) {
      row_sum += std::abs(problem.A.value[k]);
    }
    row_inf = std::max(row_inf, row_sum);
  }
  const double x_inf = inf_norm(x);
  const double y_inf = inf_norm(y);
  const double c_inf = inf_norm(c);
  const double z_inf = inf_norm(z);
  double column_inf = 0.0;
  for (double value : column_sum_work) column_inf = std::max(column_inf, value);
  const double primal_denominator =
      std::max(1.0, std::max(b_inf, row_inf * x_inf));
  metrics.primal_eq_abs = primal_abs;
  metrics.primal_eq_rel = primal_abs / primal_denominator;

  double dual_abs = 0.0;
  for (int j = 0; j < problem.n; ++j) {
    dual_abs = std::max(dual_abs, std::abs(c[j] - at_y_work[j] - z[j]));
  }
  const double dual_denominator =
      std::max(1.0, std::max(c_inf, std::max(z_inf, column_inf * y_inf)));
  metrics.dual_eq_abs = dual_abs;
  metrics.dual_eq_rel = dual_abs / dual_denominator;

  metrics.primal_cone_violation = maximum_cone_violation(problem, x);
  metrics.dual_cone_violation = maximum_cone_violation(problem, z);

  const double primal_objective = dot_span(c, x);
  const double dual_objective = dot_span(b, y);
  metrics.complementarity_gap = dot_span(x, z);
  metrics.objective_gap_rel =
      std::abs(primal_objective - dual_objective) /
      std::max(1.0, std::max(std::abs(primal_objective), std::abs(dual_objective)));
  metrics.status = Status::Optimal;
  return metrics;
}

class SparseCholesky {
public:
  ~SparseCholesky() {
#if defined(GSB_SOCP_HAVE_ACCELERATE)
    if (acc_numeric_ready_) SparseCleanup(acc_factor_);
    if (acc_symbolic_ready_) SparseCleanup(acc_symbolic_);
#endif
  }

  bool analyze(const CscMatrix& matrix) {
    n_ = matrix.rows;
    std::vector<std::vector<int>> columns(n_);
    std::vector<int> seen(n_, -1);
    row_factors_.assign(n_, {});
    for (int k = 0; k < n_; ++k) {
      std::vector<int>& pattern = columns[k];
      for (int p = matrix.col_ptr[k]; p < matrix.col_ptr[k + 1]; ++p) {
        const int row = matrix.row_index[p];
        if (row >= k && seen[row] != k) {
          seen[row] = k;
          pattern.push_back(row);
        }
      }
      for (int prior : row_factors_[k]) {
        for (int row : columns[prior]) {
          if (row >= k && seen[row] != k) {
            seen[row] = k;
            pattern.push_back(row);
          }
        }
      }
      std::sort(pattern.begin(), pattern.end());
      pattern.erase(std::unique(pattern.begin(), pattern.end()), pattern.end());
      for (int row : pattern) {
        if (row > k) row_factors_[row].push_back(k);
      }
    }
    l_ptr_.assign(n_ + 1, 0);
    for (int k = 0; k < n_; ++k) {
      l_ptr_[k + 1] = l_ptr_[k] + static_cast<int>(columns[k].size());
    }
    l_index_.resize(l_ptr_[n_]);
    l_value_.assign(l_ptr_[n_], 0.0);
    for (int k = 0; k < n_; ++k) {
      std::copy(columns[k].begin(), columns[k].end(),
                l_index_.begin() + l_ptr_[k]);
    }
    work_.assign(n_, 0.0);
    mark_.assign(n_, -1);
#if defined(GSB_SOCP_HAVE_ACCELERATE)
    accelerate_enabled_ = n_ > 0 &&
                         std::getenv("GSB_SOCP_NO_ACCELERATE") == nullptr;
    if (accelerate_enabled_) {
      acc_starts_.assign(n_ + 1, 0);
      for (int k = 0; k <= n_; ++k) acc_starts_[k] = matrix.col_ptr[k];
      acc_diag_pos_.resize(n_);
      for (int k = 0; k < n_; ++k) {
        const auto begin = matrix.row_index.begin() + matrix.col_ptr[k];
        const auto end = matrix.row_index.begin() + matrix.col_ptr[k + 1];
        const auto it = std::lower_bound(begin, end, k);
        acc_diag_pos_[k] = static_cast<int>(it - matrix.row_index.begin());
      }
      SparseAttributes_t attributes{};
      attributes.kind = SparseSymmetric;
      attributes.triangle = SparseLowerTriangle;
      acc_matrix_ = SparseMatrix_Double{};
      acc_matrix_.structure.rowCount = n_;
      acc_matrix_.structure.columnCount = n_;
      acc_matrix_.structure.columnStarts = acc_starts_.data();
      acc_matrix_.structure.rowIndices =
          const_cast<int*>(matrix.row_index.data());
      acc_matrix_.structure.attributes = attributes;
      acc_matrix_.structure.blockSize = 1;
      acc_matrix_.data = const_cast<Real*>(matrix.value.data());
      acc_symbolic_ = SparseFactor(SparseFactorizationCholesky,
                                   acc_matrix_.structure);
      acc_symbolic_ready_ = acc_symbolic_.status == SparseStatusOK;
      if (acc_symbolic_ready_) {
        acc_refactor_work_.resize(
            std::max<std::size_t>(1, acc_symbolic_.workspaceSize_Double));
      } else {
        accelerate_enabled_ = false;
      }
    }
#endif
    return true;
  }

  int nonzeros() const noexcept { return l_ptr_.empty() ? 0 : l_ptr_[n_]; }

  bool factor(CscMatrix& matrix, Real diagonal_shift) {
    if (matrix.rows != n_ || static_cast<int>(matrix.col_ptr.size()) != n_ + 1) {
      return false;
    }
#if defined(GSB_SOCP_HAVE_ACCELERATE)
    if (accelerate_enabled_) return factor_accelerate(matrix, diagonal_shift);
#endif
    std::fill(mark_.begin(), mark_.end(), -1);
    for (int k = 0; k < n_; ++k) {
      for (int p = matrix.col_ptr[k]; p < matrix.col_ptr[k + 1]; ++p) {
        const int row = matrix.row_index[p];
        if (row >= k) {
          work_[row] = matrix.value[p];
          mark_[row] = k;
        }
      }
      for (int p = l_ptr_[k]; p < l_ptr_[k + 1]; ++p) {
        const int row = l_index_[p];
        if (mark_[row] != k) {
          work_[row] = 0.0;
          mark_[row] = k;
        }
      }
      work_[k] += diagonal_shift;
      for (int prior : row_factors_[k]) {
        const auto begin = l_index_.begin() + l_ptr_[prior];
        const auto end = l_index_.begin() + l_ptr_[prior + 1];
        const auto it = std::lower_bound(begin, end, k);
        if (it == end || *it != k) return false;
        const int position = static_cast<int>(it - l_index_.begin());
        const Real factor = l_value_[position];
        for (int p = l_ptr_[prior]; p < l_ptr_[prior + 1]; ++p) {
          const int row = l_index_[p];
          if (row >= k) work_[row] -= factor * l_value_[p];
        }
      }
      const Real pivot = work_[k];
      if (!std::isfinite(pivot) || pivot <= 0.0) return false;
      const Real root = std::sqrt(pivot);
      l_value_[l_ptr_[k]] = root;
      for (int p = l_ptr_[k] + 1; p < l_ptr_[k + 1]; ++p) {
        const int row = l_index_[p];
        l_value_[p] = work_[row] / root;
      }
    }
    return true;
  }

  void solve_in_place(std::vector<Real>& rhs) const {
#if defined(GSB_SOCP_HAVE_ACCELERATE)
    if (accelerate_enabled_) {
      if (acc_solve_work_.empty()) acc_solve_work_.assign(64, 0);
      DenseVector_Double xb{n_, rhs.data()};
      SparseSolve(acc_factor_, xb, acc_solve_work_.data());
      return;
    }
#endif
    for (int col = 0; col < n_; ++col) {
      const Real diagonal = l_value_[l_ptr_[col]];
      rhs[col] /= diagonal;
      for (int p = l_ptr_[col] + 1; p < l_ptr_[col + 1]; ++p) {
        rhs[l_index_[p]] -= l_value_[p] * rhs[col];
      }
    }
    for (int row = n_ - 1; row >= 0; --row) {
      Real value = rhs[row];
      for (int p = l_ptr_[row] + 1; p < l_ptr_[row + 1]; ++p) {
        value -= l_value_[p] * rhs[l_index_[p]];
      }
      rhs[row] = value / l_value_[l_ptr_[row]];
    }
  }

  void multiply_lower(const CscMatrix& matrix, std::span<const Real> vector,
                      std::vector<Real>& result) const {
    result.assign(n_, 0.0);
    for (int col = 0; col < n_; ++col) {
      for (int p = matrix.col_ptr[col]; p < matrix.col_ptr[col + 1]; ++p) {
        const int row = matrix.row_index[p];
        const Real value = matrix.value[p];
        result[row] += value * vector[col];
        if (row != col) result[col] += value * vector[row];
      }
    }
  }

private:
#if defined(GSB_SOCP_HAVE_ACCELERATE)
  bool factor_accelerate(CscMatrix& matrix, Real diagonal_shift) {
    if (!acc_symbolic_ready_) return false;
    acc_matrix_.data = matrix.value.data();
    if (diagonal_shift != 0.0) {
      for (int k = 0; k < n_; ++k) {
        matrix.value[acc_diag_pos_[k]] += diagonal_shift;
      }
    }
    if (!acc_numeric_ready_) {
      acc_factor_ = SparseFactor(acc_symbolic_, acc_matrix_);
      acc_numeric_ready_ = true;
      if (acc_factor_.status != SparseStatusOK) return false;
      const std::size_t solve_bytes =
          acc_factor_.solveWorkspaceRequiredStatic +
          static_cast<std::size_t>(acc_factor_.solveWorkspaceRequiredPerRHS);
      acc_solve_work_.assign(std::max<std::size_t>(64, solve_bytes), 0);
      return true;
    }
    SparseRefactor(acc_matrix_, &acc_factor_,
                   _SparseDefaultNumericFactorOptions_Double,
                   acc_refactor_work_.data());
    return acc_factor_.status == SparseStatusOK;
  }
#endif

  int n_ = 0;
  std::vector<int> l_ptr_;
  std::vector<int> l_index_;
  std::vector<Real> l_value_;
  std::vector<int> mark_;
  std::vector<Real> work_;
  std::vector<std::vector<int>> row_factors_;
#if defined(GSB_SOCP_HAVE_ACCELERATE)
  bool accelerate_enabled_ = false;
  bool acc_symbolic_ready_ = false;
  bool acc_numeric_ready_ = false;
  SparseMatrix_Double acc_matrix_{};
  SparseOpaqueSymbolicFactorization acc_symbolic_{};
  SparseOpaqueFactorization_Double acc_factor_{};
  std::vector<long> acc_starts_;
  std::vector<int> acc_diag_pos_;
  std::vector<char> acc_refactor_work_;
  mutable std::vector<char> acc_solve_work_;
#endif
};

}  // namespace

const char* status_name(Status status) noexcept {
  switch (status) {
    case Status::Optimal: return "optimal";
    case Status::Infeasible: return "infeasible";
    case Status::Unbounded: return "unbounded";
    case Status::InvalidInput: return "invalid_input";
    case Status::NumericalFailure: return "numerical_failure";
    case Status::NotConfigured: return "not_configured";
  }
  return "unknown";
}

const char* certificate_name(CertificateKind kind) noexcept {
  switch (kind) {
    case CertificateKind::None: return "none";
    case CertificateKind::InfeasibleDualRay: return "infeasible_dual_ray";
    case CertificateKind::UnboundedPrimalRay: return "unbounded_primal_ray";
  }
  return "unknown";
}

bool validate_problem(const Problem& problem, std::string* error) {
  return validate_problem_impl(problem, error);
}

struct CoreOutput {
  Status status = Status::InvalidInput;
  CertificateKind certificate_kind = CertificateKind::None;
  Metrics metrics;
  std::vector<double> x;
  std::vector<double> y;
  std::vector<double> z;
  std::vector<double> certificate;
  std::string message;
};

class CoreSolver {
public:
  CoreSolver(Problem problem, Options options)
      : problem_(std::move(problem)), options_(options) {
    if (std::getenv("GSB_SOCP_VERBOSE") != nullptr) options_.verbose = true;
    std::string error;
    if (!prepare_problem(problem_, prepared_, error)) {
      valid_ = false;
      prepare_error_ = error;
      return;
    }
    valid_ = true;
    const int n = prepared_.n;
    const int m = prepared_.m;
    result_.x.assign(n, 0.0);
    result_.y.assign(problem_.m, 0.0);
    result_.z.assign(n, 0.0);
    best_x_.assign(n, 0.0);
    best_y_.assign(problem_.m, 0.0);
    best_z_.assign(n, 0.0);
    c_canonical_.resize(n);
    c_u_.resize(n);
    ax_work_.resize(m);
    at_y_work_.resize(n);
    column_sum_work_.resize(n);
    x_.assign(n, 0.0);
    y_.assign(prepared_.active_m, 0.0);
    z_.assign(n, 0.0);
    at_y_.assign(n, 0.0);
    rd_.assign(n, 0.0);
    ax_.assign(m, 0.0);
    rp_.assign(prepared_.active_m, 0.0);
    drd_.assign(n, 0.0);
    adrd_.assign(prepared_.active_m, 0.0);
    dx_.assign(n, 0.0);
    at_dy_.assign(n, 0.0);
    dy_.assign(prepared_.active_m, 0.0);
    rhs_y_.assign(prepared_.active_m, 0.0);
    k_product_.assign(prepared_.active_m, 0.0);
    k_residual_.assign(prepared_.active_m, 0.0);
    k_correction_.assign(prepared_.active_m, 0.0);
    x_trial_.assign(n, 0.0);
    y_trial_.assign(prepared_.active_m, 0.0);
    z_trial_.assign(n, 0.0);
    rd_trial_.assign(n, 0.0);
    rp_trial_.assign(prepared_.active_m, 0.0);
    at_y_trial_.assign(n, 0.0);
    ax_trial_.assign(m, 0.0);
    cone_det_.resize(prepared_.cones.size());
    cone_det_trial_.resize(prepared_.cones.size());
    row_max_.assign(prepared_.active_m, 0.0);
    cone_max_.assign(prepared_.cones.size(), 0.0);
    row_scale_.assign(prepared_.active_m, 1.0);
    cone_scale_.assign(prepared_.cones.size(), 1.0);
    u_work_.assign(prepared_.active_m, 0.0);
    row_mark_.assign(prepared_.active_m, 0);
    build_k_pattern();
    build_assembly_plan();
    chol_.analyze(k_matrix_);
    if (std::getenv("GSB_SOCP_DEBUG") != nullptr) {
      std::fprintf(stderr,
                   "[core] n=%d active_m=%d nnzA=%zu cones=%zu K_nnz=%d L_nnz=%d\n",
                   prepared_.n, prepared_.active_m, prepared_.a.value.size(),
                   prepared_.cones.size(), k_matrix_.col_ptr[prepared_.active_m],
                   chol_.nonzeros());
    }
  }

  bool valid() const noexcept { return valid_; }
  const std::string& prepare_error() const noexcept { return prepare_error_; }
  CoreOutput& output() noexcept { return result_; }
  const CoreOutput& output() const noexcept { return result_; }
  int factorizations() const noexcept { return factor_count_; }

  Status run_main(std::span<const double> c, std::span<const double> b) {
    result_.status = Status::NumericalFailure;
    result_.certificate_kind = CertificateKind::None;
    result_.certificate.clear();
    result_.metrics = Metrics{};
    result_.metrics.status = Status::NumericalFailure;
    result_.message.clear();
    has_best_ = false;
    best_score_ = std::numeric_limits<double>::infinity();
    if (static_cast<int>(result_.x.size()) != prepared_.n) result_.x.assign(prepared_.n, 0.0);
    if (static_cast<int>(result_.y.size()) != problem_.m) result_.y.assign(problem_.m, 0.0);
    if (static_cast<int>(result_.z.size()) != prepared_.n) result_.z.assign(prepared_.n, 0.0);
    factor_count_ = 0;
    if (!valid_) {
      result_.status = Status::InvalidInput;
      result_.message = prepare_error_;
      return result_.status;
    }
    if (c.size() != static_cast<std::size_t>(prepared_.n) ||
        b.size() != static_cast<std::size_t>(problem_.m)) {
      result_.status = Status::InvalidInput;
      result_.message = "solve input size mismatch";
      return result_.status;
    }
    for (double value : c) {
      if (!finite_value(value)) {
        result_.status = Status::InvalidInput;
        result_.message = "non-finite objective coefficient";
        return result_.status;
      }
    }
    for (double value : b) {
      if (!finite_value(value)) {
        result_.status = Status::InvalidInput;
        result_.message = "non-finite right-hand side";
        return result_.status;
      }
    }

    for (int original_row = 0; original_row < problem_.m; ++original_row) {
      if (prepared_.original_row_to_active[original_row] < 0 && b[original_row] != 0.0) {
        return make_zero_row_certificate(original_row, b[original_row]);
      }
    }

    const auto start = std::chrono::steady_clock::now();
    scale_data(c, b);

    bool all_zero_c = true;
    for (double value : c) {
      if (value != 0.0) { all_zero_c = false; break; }
    }
    if (all_zero_c) return run_zero_objective(c, b, start);

    std::fill(x_.begin(), x_.end(), 0.0);
    for (const ConeInfo& cone : prepared_.cones) x_[cone.begin] = 1.0;
    std::fill(y_.begin(), y_.end(), 0.0);
    std::fill(z_.begin(), z_.end(), 0.0);
    for (const ConeInfo& cone : prepared_.cones) z_[cone.begin] = 1.0;
    if (prepared_.active_m > 0) {
      for (int j = 0; j < prepared_.n; ++j) {
        rd_[j] = cs_[j] - z_[j];
      }
      std::fill(rhs_y_.begin(), rhs_y_.end(), 0.0);
      for (int j = 0; j < prepared_.n; ++j) {
        for (int p = prepared_.a.col_ptr[j]; p < prepared_.a.col_ptr[j + 1]; ++p) {
          rhs_y_[prepared_.a.row_index[p]] += a_scaled_[p] * rd_[j];
        }
      }
      solve_linear_system(rhs_y_, y_);
    }
    Real mu = 1.0;
    Real residual = 1.0;
    int outer_iterations = 0;
    int newton_iterations = 0;
    bool converged = false;
    int target_holds = 0;
    double candidate_score = 1.0;

    for (outer_iterations = 0; outer_iterations < options_.max_outer_iterations;
         ++outer_iterations) {
      residual = evaluate_residuals(mu, x_, y_, z_, rd_, rp_, at_y_, ax_, cone_det_);
      if (!std::isfinite(residual)) break;
      residual_norm_ = residual;
      if (options_.verbose) {
        std::fprintf(stderr, "[outer %d] mu=%.6e residual=%.12e x1=%.12g y=%.12g\n",
                     outer_iterations, mu, residual,
                     prepared_.n > 1 ? x_[1] : x_[0],
                     prepared_.active_m > 0 ? y_[0] : 0.0);
      }
      const Real objective_scale =
          std::max(1.0, std::max(std::abs(dot_real(cs_, x_)),
                                 std::abs(dot_real(bs_, y_))));
      const Real mu_target =
          1.0e-12 * objective_scale / static_cast<Real>(prepared_.cones.size());
      const Real newton_tolerance =
          mu <= mu_target * 16.0 ? 1.0e-12 : 1.0e-9;
      for (int inner = 0; inner < options_.max_newton_iterations; ++inner) {
        if (residual <= newton_tolerance) break;
        if (!newton_step(mu)) break;
        ++newton_iterations;
        residual = evaluate_residuals(mu, x_, y_, z_, rd_, rp_, at_y_, ax_, cone_det_);
        if (!std::isfinite(residual)) break;
        residual_norm_ = residual;
        if (options_.verbose) {
          std::fprintf(stderr, "  newton %d residual=%.12e x1=%.12g y=%.12g\n",
                       newton_iterations, residual,
                       prepared_.n > 1 ? x_[1] : x_[0],
                       prepared_.active_m > 0 ? y_[0] : 0.0);
        }
      }
      candidate_score = capture_best(c, b);
      if (options_.verbose) {
        std::fprintf(stderr, "[capture %d] score=%.6e best=%.6e mu_target=%.3e\n",
                     outer_iterations, candidate_score, best_score_, mu_target);
      }
      if (candidate_score <= options_.tolerance) {
        converged = true;
        break;
      }
      if (mu <= mu_target * 1.0001 && residual <= 1.0e-10) {
        ++target_holds;
      } else {
        target_holds = 0;
      }
      if (target_holds >= 4) break;
      if (mu > mu_target) {
        const Real next_mu = mu * 0.25;
        mu = next_mu < mu_target ? mu_target : next_mu;
      } else {
        mu = mu_target;
      }
    }

    if (has_best_) {
      result_.x = best_x_;
      result_.y = best_y_;
      result_.z = best_z_;
      result_.metrics = best_metrics_;
    } else {
      map_outputs_to_original();
      result_.metrics = compute_metrics(problem_, result_.x, result_.y, result_.z,
                                         c, b, ax_work_, at_y_work_,
                                         column_sum_work_);
    }
    result_.metrics.outer_iterations = outer_iterations + 1;
    result_.metrics.newton_iterations = newton_iterations;
    result_.metrics.factorizations = factor_count_;
    result_.metrics.solve_seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    const double required = options_.tolerance;
    const bool quality =
        result_.metrics.primal_eq_rel <= required &&
        result_.metrics.dual_eq_rel <= required &&
        result_.metrics.primal_cone_violation <= required &&
        result_.metrics.dual_cone_violation <= required &&
        result_.metrics.objective_gap_rel <= required &&
        std::isfinite(result_.metrics.primal_eq_abs) &&
        std::isfinite(result_.metrics.dual_eq_abs);
    if (converged && quality) {
      result_.status = Status::Optimal;
      result_.message = "optimal";
    } else {
      result_.status = Status::NumericalFailure;
      char buffer[256];
      std::snprintf(buffer, sizeof(buffer),
                    "barrier did not reach required accuracy (score=%.3e best=%.3e residual=%.3e outer=%d newton=%d)",
                    candidate_score, best_score_, residual, outer_iterations,
                    newton_iterations);
      result_.message = buffer;
    }
    result_.metrics.status = result_.status;
    return result_.status;
  }

private:
  static Real dot_real(std::span<const Real> a, std::span<const Real> b) {
    Real sum = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) sum += a[i] * b[i];
    return sum;
  }

  Status make_zero_row_certificate(int original_row, double rhs) {
    result_.status = Status::Infeasible;
    result_.certificate_kind = CertificateKind::InfeasibleDualRay;
    result_.certificate.assign(problem_.m + problem_.n, 0.0);
    double* y_cert = result_.certificate.data();
    y_cert[original_row] = rhs > 0.0 ? -1.0 : 1.0;
    result_.metrics.certificate_objective = rhs * y_cert[original_row];
    result_.metrics.certificate_violation = 0.0;
    result_.metrics.status = Status::Infeasible;
    result_.message = "zero equality row with nonzero right-hand side";
    return result_.status;
  }

  Status run_zero_objective(std::span<const double> /*c*/,
                            std::span<const double> b,
                            std::chrono::steady_clock::time_point start) {
    std::vector<double> artificial_c(prepared_.n, 0.0);
    for (const ConeInfo& cone : prepared_.cones) artificial_c[cone.begin] = 1.0;
    const Status artificial_status = run_main(artificial_c, b);
    if (artificial_status != Status::Optimal) return artificial_status;
    std::fill(result_.y.begin(), result_.y.end(), 0.0);
    std::fill(result_.z.begin(), result_.z.end(), 0.0);
    result_.metrics = compute_metrics(problem_, result_.x, result_.y, result_.z,
                                     problem_.c, b, ax_work_, at_y_work_,
                                     column_sum_work_);
    result_.metrics.solve_seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    result_.metrics.status = Status::Optimal;
    if (result_.metrics.primal_eq_rel <= options_.tolerance &&
        result_.metrics.primal_cone_violation <= options_.tolerance) {
      result_.status = Status::Optimal;
      result_.message = "zero objective: feasible point returned";
      return Status::Optimal;
    }
    result_.status = Status::NumericalFailure;
    result_.message = "zero objective feasibility polishing failed";
    return result_.status;
  }

  void scale_data(std::span<const double> c, std::span<const double> b) {
    transform_objective_to_canonical(prepared_, c, c_canonical_);
    const int ma = prepared_.active_m;
    std::fill(row_max_.begin(), row_max_.end(), 0.0);
    std::fill(cone_max_.begin(), cone_max_.end(), 0.0);
    for (int j = 0; j < prepared_.n; ++j) {
      for (int p = prepared_.a.col_ptr[j]; p < prepared_.a.col_ptr[j + 1]; ++p) {
        const int ra = prepared_.a.row_index[p];
        const Real coefficient = prepared_.a.value[p];
        row_max_[ra] = std::max(row_max_[ra], std::abs(coefficient));
      }
    }
    for (int ra = 0; ra < ma; ++ra) {
      row_scale_[ra] = 1.0 / std::max(1.0, row_max_[ra]);
    }
    for (int j = 0; j < prepared_.n; ++j) {
      const int ci = prepared_.cone_of_variable[j];
      for (int p = prepared_.a.col_ptr[j]; p < prepared_.a.col_ptr[j + 1]; ++p) {
        const int ra = prepared_.a.row_index[p];
        cone_max_[ci] = std::max(cone_max_[ci],
                                 row_scale_[ra] * std::abs(prepared_.a.value[p]));
      }
    }
    for (int ci = 0; ci < static_cast<int>(prepared_.cones.size()); ++ci) {
      cone_scale_[ci] = 1.0 / std::max(1.0, cone_max_[ci]);
    }
    a_scaled_.resize(prepared_.a.value.size());
    cs_.resize(prepared_.n);
    bs_.resize(ma);
    for (int j = 0; j < prepared_.n; ++j) {
      const int ci = prepared_.cone_of_variable[j];
      const Real cone_scale = cone_scale_[ci];
      cs_[j] = cone_scale * c_canonical_[j];
      for (int p = prepared_.a.col_ptr[j]; p < prepared_.a.col_ptr[j + 1]; ++p) {
        const int ra = prepared_.a.row_index[p];
        a_scaled_[p] = row_scale_[ra] * prepared_.a.value[p] * cone_scale;
      }
    }
    for (int ra = 0; ra < ma; ++ra) {
      const int original_row = prepared_.active_row_to_original[ra];
      bs_[ra] = row_scale_[ra] * static_cast<Real>(b[original_row]);
    }
  }

  void build_k_pattern() {
    const int ma = prepared_.active_m;
    k_matrix_ = CscMatrix{};
    if (ma == 0) return;
    std::vector<std::vector<int>> columns(ma);
    std::vector<int> seen(ma, 0);
    int stamp = 0;
    for (const ConeInfo& cone : prepared_.cones) {
      ++stamp;
      std::vector<int> rows;
      for (int j = cone.begin; j < cone.begin + cone.dim; ++j) {
        for (int p = prepared_.a.col_ptr[j]; p < prepared_.a.col_ptr[j + 1]; ++p) {
          const int row = prepared_.a.row_index[p];
          if (seen[row] != stamp) {
            seen[row] = stamp;
            rows.push_back(row);
          }
        }
      }
      std::sort(rows.begin(), rows.end());
      for (std::size_t a = 0; a < rows.size(); ++a) {
        for (std::size_t b = 0; b <= a; ++b) {
          columns[rows[b]].push_back(rows[a]);
        }
      }
    }
    k_matrix_.rows = ma;
    k_matrix_.cols = ma;
    k_matrix_.col_ptr.assign(ma + 1, 0);
    for (int col = 0; col < ma; ++col) {
      std::sort(columns[col].begin(), columns[col].end());
      columns[col].erase(std::unique(columns[col].begin(), columns[col].end()),
                         columns[col].end());
      k_matrix_.col_ptr[col + 1] =
          k_matrix_.col_ptr[col] + static_cast<int>(columns[col].size());
    }
    k_matrix_.row_index.resize(k_matrix_.col_ptr[ma]);
    k_matrix_.value.assign(k_matrix_.col_ptr[ma], 0.0);
    for (int col = 0; col < ma; ++col) {
      std::copy(columns[col].begin(), columns[col].end(),
                k_matrix_.row_index.begin() + k_matrix_.col_ptr[col]);
    }
  }

  void build_assembly_plan() {
    const int ma = prepared_.active_m;
    rank_assembly_plan_.assign(prepared_.cones.size(), {});
    j_assembly_plan_.assign(prepared_.cones.size(), {});
    std::vector<int> seen(ma, 0);
    int stamp = 0;
    for (int ci = 0; ci < static_cast<int>(prepared_.cones.size()); ++ci) {
      const ConeInfo& cone = prepared_.cones[ci];
      ++stamp;
      std::vector<int> rows;
      for (int j = cone.begin; j < cone.begin + cone.dim; ++j) {
        for (int p = prepared_.a.col_ptr[j]; p < prepared_.a.col_ptr[j + 1]; ++p) {
          const int row = prepared_.a.row_index[p];
          if (seen[row] != stamp) {
            seen[row] = stamp;
            rows.push_back(row);
          }
        }
      }
      std::sort(rows.begin(), rows.end());
      rank_assembly_plan_[ci].reserve(rows.size() * (rows.size() + 1) / 2);
      for (std::size_t a = 0; a < rows.size(); ++a) {
        for (std::size_t b = 0; b <= a; ++b) {
          const int row_a = rows[a];
          const int row_b = rows[b];
          rank_assembly_plan_[ci].push_back(
              {k_position(row_a, row_b), row_a, row_b});
        }
      }
      for (int local = 0; local < cone.dim; ++local) {
        const int col = cone.begin + local;
        const Real j_sign = local == 0 ? 1.0 : -1.0;
        const int p_begin = prepared_.a.col_ptr[col];
        const int p_end = prepared_.a.col_ptr[col + 1];
        for (int p1 = p_begin; p1 < p_end; ++p1) {
          const int row1 = prepared_.a.row_index[p1];
          for (int p2 = p1; p2 < p_end; ++p2) {
            const int row2 = prepared_.a.row_index[p2];
            const int high = std::max(row1, row2);
            const int low = std::min(row1, row2);
            j_assembly_plan_[ci].push_back(
                {k_position(high, low), p1, p2, j_sign});
          }
        }
      }
    }
  }

  int k_position(int row, int col) const {
    const auto begin = k_matrix_.row_index.begin() + k_matrix_.col_ptr[col];
    const auto end = k_matrix_.row_index.begin() + k_matrix_.col_ptr[col + 1];
    const auto it = std::lower_bound(begin, end, row);
    return static_cast<int>(it - k_matrix_.row_index.begin());
  }

  void add_k_entry(int row, int col, Real value) {
    k_matrix_.value[k_position(row, col)] += value;
  }

  void assemble_k() {
    std::fill(k_matrix_.value.begin(), k_matrix_.value.end(), 0.0);
    for (const ConeInfo& cone : prepared_.cones) {
      ++assembly_stamp_;
      const std::uint64_t stamp = assembly_stamp_;
      const int begin = cone.begin;
      const int dim = cone.dim;
      Real determinant = 0.0;
      for (int k = 0; k < dim; ++k) determinant += 0.0;
      const Real x0 = x_[begin];
      Real radial_square = 0.0;
      for (int k = 1; k < dim; ++k) {
        radial_square += x_[begin + k] * x_[begin + k];
      }
      determinant = x0 * x0 - radial_square;
      cone_det_[prepared_.cone_of_variable[begin]] = determinant;
      for (int k = 0; k < dim; ++k) {
        const int col = begin + k;
        const Real x_value = x_[col];
        for (int p = prepared_.a.col_ptr[col]; p < prepared_.a.col_ptr[col + 1]; ++p) {
          const int row = prepared_.a.row_index[p];
          if (row_mark_[row] != stamp) {
            row_mark_[row] = stamp;
            u_work_[row] = 0.0;
          }
          u_work_[row] += a_scaled_[p] * x_value;
        }
      }
      const int cone_index = prepared_.cone_of_variable[begin];
      for (const RankAssemblyEvent& event : rank_assembly_plan_[cone_index]) {
        k_matrix_.value[event.k_position] +=
            2.0 * u_work_[event.row_a] * u_work_[event.row_b];
      }
      for (const JAssemblyEvent& event : j_assembly_plan_[cone_index]) {
        const Real contribution =
            -determinant * event.j_sign *
            a_scaled_[event.p1] * a_scaled_[event.p2];
        k_matrix_.value[event.k_position] += contribution;
      }
    }
  }

  Real evaluate_residuals(Real mu, const std::vector<Real>& x_value,
                          const std::vector<Real>& y_value,
                          std::vector<Real>& z_value,
                          std::vector<Real>& dual_residual,
                          std::vector<Real>& primal_residual,
                          std::vector<Real>& at_y,
                          std::vector<Real>& ax_value,
                          std::vector<Real>& determinants) {
    const int n = prepared_.n;
    const int ma = prepared_.active_m;
    determinants.resize(prepared_.cones.size());
    bool interior = true;
    for (int ci = 0; ci < static_cast<int>(prepared_.cones.size()); ++ci) {
      const ConeInfo& cone = prepared_.cones[ci];
      const int b = cone.begin;
      const int d = cone.dim;
      const Real x0 = x_value[b];
      Real radial_square = 0.0;
      for (int k = 1; k < d; ++k) {
        radial_square += x_value[b + k] * x_value[b + k];
      }
      const Real determinant = x0 * x0 - radial_square;
      determinants[ci] = determinant;
      if (!std::isfinite(determinant) || determinant <= 0.0) interior = false;
      const Real inverse = 1.0 / determinant;
      z_value[b] = mu * x0 * inverse;
      for (int k = 1; k < d; ++k) {
        z_value[b + k] = -mu * x_value[b + k] * inverse;
      }
    }
    std::fill(at_y.begin(), at_y.end(), 0.0);
    for (int j = 0; j < n; ++j) {
      for (int p = prepared_.a.col_ptr[j]; p < prepared_.a.col_ptr[j + 1]; ++p) {
        at_y[j] += a_scaled_[p] * y_value[prepared_.a.row_index[p]];
      }
    }
    for (int j = 0; j < n; ++j) {
      dual_residual[j] = cs_[j] - at_y[j] - z_value[j];
    }
    std::fill(ax_value.begin(), ax_value.end(), 0.0);
    for (int j = 0; j < n; ++j) {
      for (int p = prepared_.a.col_ptr[j]; p < prepared_.a.col_ptr[j + 1]; ++p) {
        ax_value[prepared_.a.row_index[p]] += a_scaled_[p] * x_value[j];
      }
    }
    for (int row = 0; row < ma; ++row) {
      primal_residual[row] = bs_[row] - ax_value[row];
    }
    if (!interior) return std::numeric_limits<Real>::infinity();
    Real primal_scale = 1.0;
    Real dual_scale = 1.0;
    for (Real value : bs_) primal_scale = std::max(primal_scale, std::abs(value));
    for (Real value : ax_value) primal_scale = std::max(primal_scale, std::abs(value));
    for (Real value : cs_) dual_scale = std::max(dual_scale, std::abs(value));
    for (Real value : at_y) dual_scale = std::max(dual_scale, std::abs(value));
    for (Real value : z_value) dual_scale = std::max(dual_scale, std::abs(value));
    Real primal_norm = 0.0;
    Real dual_norm = 0.0;
    for (Real value : primal_residual) primal_norm = std::max(primal_norm, std::abs(value));
    for (Real value : dual_residual) dual_norm = std::max(dual_norm, std::abs(value));
    return std::max(primal_norm / primal_scale, dual_norm / dual_scale);
  }

  bool solve_linear_system(const std::vector<Real>& rhs, std::vector<Real>& solution) {
    const int ma = prepared_.active_m;
    if (ma == 0) {
      solution.clear();
      return true;
    }
    const auto timing_start = std::chrono::steady_clock::now();
    assemble_k();
    const auto timing_assembled = std::chrono::steady_clock::now();
    ++factor_count_;
    bool factored = chol_.factor(k_matrix_, 0.0);
    if (!factored) {
      Real maximum = 1.0;
      for (Real value : k_matrix_.value) maximum = std::max(maximum, std::abs(value));
      const Real shift = 1.0e-14 * maximum;
      factored = chol_.factor(k_matrix_, shift);
    }
    if (!factored) {
      if (options_.verbose) std::fprintf(stderr, "    Cholesky factorization failed\n");
      return false;
    }
    const auto timing_factored = std::chrono::steady_clock::now();
    solution = rhs;
    chol_.solve_in_place(solution);
    for (int pass = 0; pass < options_.refinement_passes; ++pass) {
      chol_.multiply_lower(k_matrix_, solution, k_product_);
      for (int row = 0; row < ma; ++row) {
        k_residual_[row] = rhs[row] - k_product_[row];
        k_correction_[row] = k_residual_[row];
      }
      chol_.solve_in_place(k_correction_);
      for (int row = 0; row < ma; ++row) solution[row] += k_correction_[row];
    }
    if (std::getenv("GSB_SOCP_DEBUG") != nullptr) {
      const auto timing_end = std::chrono::steady_clock::now();
      std::fprintf(stderr,
                   "[linear] K=%d L=%d assemble_ms=%.3f factor_ms=%.3f refine_ms=%.3f total_ms=%.3f\n",
                   k_matrix_.col_ptr[ma], chol_.nonzeros(),
                   std::chrono::duration<double, std::milli>(timing_assembled - timing_start).count(),
                   std::chrono::duration<double, std::milli>(timing_factored - timing_assembled).count(),
                   std::chrono::duration<double, std::milli>(timing_end - timing_factored).count(),
                   std::chrono::duration<double, std::milli>(timing_end - timing_start).count());
    }
    return true;
  }

  bool newton_step(Real mu) {
    const int n = prepared_.n;
    const int ma = prepared_.active_m;
    for (int ci = 0; ci < static_cast<int>(prepared_.cones.size()); ++ci) {
      const ConeInfo& cone = prepared_.cones[ci];
      const int b = cone.begin;
      const int d = cone.dim;
      const Real determinant = cone_det_[ci];
      Real dot_value = 0.0;
      for (int k = 0; k < d; ++k) dot_value += x_[b + k] * rd_[b + k];
      drd_[b] = 2.0 * x_[b] * dot_value - determinant * rd_[b];
      for (int k = 1; k < d; ++k) {
        drd_[b + k] =
            2.0 * x_[b + k] * dot_value + determinant * rd_[b + k];
      }
    }
    std::fill(adrd_.begin(), adrd_.end(), 0.0);
    for (int j = 0; j < n; ++j) {
      for (int p = prepared_.a.col_ptr[j]; p < prepared_.a.col_ptr[j + 1]; ++p) {
        adrd_[prepared_.a.row_index[p]] += a_scaled_[p] * drd_[j];
      }
    }
    for (int row = 0; row < ma; ++row) {
      rhs_y_[row] = adrd_[row] + mu * rp_[row];
    }
    if (!solve_linear_system(rhs_y_, dy_)) {
      if (options_.verbose) std::fprintf(stderr, "    linear Newton solve failed\n");
      return false;
    }

    std::fill(at_dy_.begin(), at_dy_.end(), 0.0);
    for (int j = 0; j < n; ++j) {
      for (int p = prepared_.a.col_ptr[j]; p < prepared_.a.col_ptr[j + 1]; ++p) {
        at_dy_[j] += a_scaled_[p] * dy_[prepared_.a.row_index[p]];
      }
    }
    for (int ci = 0; ci < static_cast<int>(prepared_.cones.size()); ++ci) {
      const ConeInfo& cone = prepared_.cones[ci];
      const int b = cone.begin;
      const int d = cone.dim;
      const Real determinant = cone_det_[ci];
      Real dot_value = 0.0;
      for (int k = 0; k < d; ++k) {
        const Real v = at_dy_[b + k] - rd_[b + k];
        dot_value += x_[b + k] * v;
      }
      dx_[b] = (2.0 * x_[b] * dot_value -
                determinant * (at_dy_[b] - rd_[b])) / mu;
      for (int k = 1; k < d; ++k) {
        dx_[b + k] =
            (2.0 * x_[b + k] * dot_value +
             determinant * (at_dy_[b + k] - rd_[b + k])) / mu;
      }
    }

    const Real current_residual = residual_norm_;
    Real alpha = 1.0;
    bool accepted = false;
    Real trial_residual = current_residual;
    for (int line_search = 0; line_search < 40; ++line_search) {
      for (int j = 0; j < n; ++j) x_trial_[j] = x_[j] + alpha * dx_[j];
      for (int row = 0; row < ma; ++row) y_trial_[row] = y_[row] + alpha * dy_[row];
      trial_residual = evaluate_residuals(
          mu, x_trial_, y_trial_, z_trial_, rd_trial_, rp_trial_,
          at_y_trial_, ax_trial_, cone_det_trial_);
      bool cone_ok = std::isfinite(trial_residual);
      for (Real determinant : cone_det_trial_) {
        if (!std::isfinite(determinant) || determinant <= 0.0) cone_ok = false;
      }
      const Real armijo_limit =
          current_residual * (1.0 - 1.0e-4 * alpha) + 1.0e-14;
      if (cone_ok && trial_residual <= armijo_limit) {
        accepted = true;
        if (options_.verbose) {
          std::fprintf(stderr, "    line accepted alpha=%.3g trial=%.6e limit=%.6e\n",
                       alpha, trial_residual, armijo_limit);
        }
        break;
      }
      alpha *= 0.5;
    }
    if (!accepted) {
      bool cone_ok = std::isfinite(trial_residual);
      for (Real determinant : cone_det_trial_) {
        if (!std::isfinite(determinant) || determinant <= 0.0) cone_ok = false;
      }
      if (cone_ok && trial_residual <= current_residual * 1.01) accepted = true;
    }
    if (!accepted) {
      if (options_.verbose) {
        std::fprintf(stderr,
                     "    line search failed last_alpha=%.3g trial=%.6e current=%.6e cone=%d\n",
                     alpha, trial_residual, current_residual,
                     static_cast<int>(std::isfinite(trial_residual)));
      }
      return false;
    }
    if (options_.verbose) {
      std::fprintf(stderr, "    line fallback accepted=%d alpha=%.3g trial=%.6e current=%.6e\n",
                   accepted, alpha, trial_residual, current_residual);
    }
    for (int j = 0; j < n; ++j) x_[j] = x_trial_[j];
    for (int row = 0; row < ma; ++row) y_[row] = y_trial_[row];
    residual_norm_ = trial_residual;
    return true;
  }

  void map_outputs_to_original() {
    std::fill(result_.x.begin(), result_.x.end(), 0.0);
    std::fill(result_.y.begin(), result_.y.end(), 0.0);
    std::fill(result_.z.begin(), result_.z.end(), 0.0);
    for (int ra = 0; ra < prepared_.active_m; ++ra) {
      const int original_row = prepared_.active_row_to_original[ra];
      result_.y[original_row] = row_scale_[ra] * y_[ra];
    }
    for (int ci = 0; ci < static_cast<int>(prepared_.cones.size()); ++ci) {
      const ConeInfo& cone = prepared_.cones[ci];
      const int b = cone.begin;
      const int d = cone.dim;
      const Real scale = cone_scale_[ci];
      if (!cone.rotated) {
        for (int k = 0; k < d; ++k) {
          result_.x[b + k] = static_cast<double>(scale * x_[b + k]);
          result_.z[b + k] = static_cast<double>(z_[b + k] / scale);
        }
      } else {
        const Real u0 = scale * x_[b];
        const Real u1 = scale * x_[b + 1];
        const Real ur0 = z_[b] / scale;
        const Real ur1 = z_[b + 1] / scale;
        result_.x[b] = static_cast<double>((u0 + u1) * kSqrtHalf);
        result_.x[b + 1] = static_cast<double>((u0 - u1) * kSqrtHalf);
        result_.z[b] = static_cast<double>((ur0 + ur1) * kSqrtHalf);
        result_.z[b + 1] = static_cast<double>((ur0 - ur1) * kSqrtHalf);
        for (int k = 2; k < d; ++k) {
          result_.x[b + k] = static_cast<double>(scale * x_[b + k]);
          result_.z[b + k] = static_cast<double>(z_[b + k] / scale);
        }
      }
    }
  }

  double capture_best(std::span<const double> c, std::span<const double> b) {
    map_outputs_to_original();
    Metrics current = compute_metrics(problem_, result_.x, result_.y, result_.z,
                                     c, b, ax_work_, at_y_work_,
                                     column_sum_work_);
    const double score = std::max({current.primal_eq_rel, current.dual_eq_rel,
                                   current.primal_cone_violation,
                                   current.dual_cone_violation,
                                   current.objective_gap_rel});
    if (!has_best_ || score < best_score_) {
      has_best_ = true;
      best_score_ = score;
      best_x_ = result_.x;
      best_y_ = result_.y;
      best_z_ = result_.z;
      best_metrics_ = current;
    }
    return score;
  }

  Problem problem_;
  Options options_;
  PreparedProblem prepared_;
  SparseCholesky chol_;
  CscMatrix k_matrix_;
  CoreOutput result_;
  std::vector<double> best_x_;
  std::vector<double> best_y_;
  std::vector<double> best_z_;
  Metrics best_metrics_;
  bool has_best_ = false;
  double best_score_ = std::numeric_limits<double>::infinity();
  bool valid_ = false;
  std::string prepare_error_;
  int factor_count_ = 0;
  std::uint64_t assembly_stamp_ = 0;
  Real residual_norm_ = 1.0;

  std::vector<Real> c_canonical_;
  std::vector<Real> c_u_;
  std::vector<double> ax_work_;
  std::vector<double> at_y_work_;
  std::vector<double> column_sum_work_;
  std::vector<Real> row_max_;
  std::vector<Real> cone_max_;
  std::vector<Real> row_scale_;
  std::vector<Real> cone_scale_;
  std::vector<Real> a_scaled_;
  std::vector<Real> cs_;
  std::vector<Real> bs_;
  std::vector<Real> x_;
  std::vector<Real> y_;
  std::vector<Real> z_;
  std::vector<Real> at_y_;
  std::vector<Real> rd_;
  std::vector<Real> ax_;
  std::vector<Real> rp_;
  std::vector<Real> cone_det_;
  std::vector<Real> u_work_;
  std::vector<std::uint64_t> row_mark_;
  std::vector<int> cone_rows_;
  struct RankAssemblyEvent {
    int k_position;
    int row_a;
    int row_b;
  };
  struct JAssemblyEvent {
    int k_position;
    int p1;
    int p2;
    Real j_sign;
  };
  std::vector<std::vector<RankAssemblyEvent>> rank_assembly_plan_;
  std::vector<std::vector<JAssemblyEvent>> j_assembly_plan_;
  std::vector<Real> drd_;
  std::vector<Real> adrd_;
  std::vector<Real> dx_;
  std::vector<Real> at_dy_;
  std::vector<Real> dy_;
  std::vector<Real> rhs_y_;
  std::vector<Real> k_product_;
  std::vector<Real> k_residual_;
  std::vector<Real> k_correction_;
  std::vector<Real> x_trial_;
  std::vector<Real> y_trial_;
  std::vector<Real> z_trial_;
  std::vector<Real> rd_trial_;
  std::vector<Real> rp_trial_;
  std::vector<Real> at_y_trial_;
  std::vector<Real> ax_trial_;
  std::vector<Real> cone_det_trial_;
};

}  // namespace gsb::socp

namespace gsb::socp {

VerificationReport verify_solution(const Problem& problem,
                                   std::span<const double> x,
                                   std::span<const double> y,
                                   std::span<const double> z,
                                   double tolerance) {
  VerificationReport report;
  if (static_cast<int>(x.size()) != problem.n ||
      static_cast<int>(y.size()) != problem.m ||
      static_cast<int>(z.size()) != problem.n ||
      tolerance <= 0.0 || !std::isfinite(tolerance)) {
    report.message = "solution size or tolerance is invalid";
    return report;
  }
  for (double value : x) {
    if (!std::isfinite(value)) { report.message = "non-finite x"; return report; }
  }
  for (double value : y) {
    if (!std::isfinite(value)) { report.message = "non-finite y"; return report; }
  }
  for (double value : z) {
    if (!std::isfinite(value)) { report.message = "non-finite z"; return report; }
  }
  std::vector<double> ax_work;
  std::vector<double> at_y_work;
  std::vector<double> column_sum_work;
  Metrics metrics = compute_metrics(problem, x, y, z, problem.c, problem.b,
                                    ax_work, at_y_work, column_sum_work);
  report.primal_eq_rel = metrics.primal_eq_rel;
  report.dual_eq_rel = metrics.dual_eq_rel;
  report.primal_cone_violation = metrics.primal_cone_violation;
  report.dual_cone_violation = metrics.dual_cone_violation;
  report.objective_gap_rel = metrics.objective_gap_rel;
  report.valid = metrics.primal_eq_rel <= tolerance &&
                 metrics.dual_eq_rel <= tolerance &&
                 metrics.primal_cone_violation <= tolerance &&
                 metrics.dual_cone_violation <= tolerance &&
                 metrics.objective_gap_rel <= tolerance;
  report.implied_status =
      report.valid ? Status::Optimal : Status::NumericalFailure;
  report.message = report.valid ? "verified" : "accuracy tolerance not met";
  return report;
}

VerificationReport verify_certificate(const Problem& problem,
                                      CertificateKind kind,
                                      std::span<const double> certificate,
                                      double tolerance) {
  VerificationReport report;
  if (tolerance <= 0.0 || !std::isfinite(tolerance)) {
    report.message = "invalid tolerance";
    return report;
  }
  for (double value : certificate) {
    if (!std::isfinite(value)) {
      report.message = "non-finite certificate";
      return report;
    }
  }

  std::vector<double> at_y(problem.n, 0.0);
  std::vector<double> ad(problem.m, 0.0);
  double equation_relative = 0.0;
  double objective = 0.0;

  if (kind == CertificateKind::InfeasibleDualRay) {
    if (certificate.size() != static_cast<std::size_t>(problem.m + problem.n)) {
      report.message = "infeasibility certificate length must be m+n";
      return report;
    }
    std::span<const double> y(certificate.data(), problem.m);
    std::span<const double> z(certificate.data() + problem.m, problem.n);
    for (int row = 0; row < problem.m; ++row) {
      for (int k = problem.A.row_ptr[row]; k < problem.A.row_ptr[row + 1]; ++k) {
        const int col = problem.A.col_index[k];
        const double coefficient = problem.A.value[k];
        at_y[col] += coefficient * y[row];
      }
    }
    double equation_abs = 0.0;
    double c_or_a_scale = 1.0;
    for (int j = 0; j < problem.n; ++j) {
      equation_abs = std::max(equation_abs, std::abs(at_y[j] - z[j]));
      c_or_a_scale = std::max(c_or_a_scale, std::abs(z[j]));
    }
    for (int row = 0; row < problem.m; ++row) {
      double row_sum = 0.0;
      for (int k = problem.A.row_ptr[row]; k < problem.A.row_ptr[row + 1]; ++k) {
        row_sum += std::abs(problem.A.value[k]);
      }
      c_or_a_scale = std::max(c_or_a_scale, row_sum * std::abs(y[row]));
    }
    equation_relative = equation_abs / std::max(1.0, c_or_a_scale);
    objective = dot_span(problem.b, y);
    const double objective_scale =
        std::max(1.0, inf_norm(problem.b) * inf_norm(y));
    report.certificate_objective = objective;
    report.certificate_violation = std::max(
        equation_relative,
        std::max(maximum_cone_violation(problem, z),
                 std::max(0.0, objective / objective_scale)));
    report.valid = equation_relative <= tolerance &&
                   maximum_cone_violation(problem, z) <= tolerance &&
                   objective / objective_scale < -tolerance;
    report.implied_status = Status::Infeasible;
    report.message = report.valid ? "infeasibility ray verified"
                                 : "infeasibility ray verification failed";
    return report;
  }

  if (kind == CertificateKind::UnboundedPrimalRay) {
    if (certificate.size() != static_cast<std::size_t>(problem.n)) {
      report.message = "unbounded certificate length must be n";
      return report;
    }
    std::span<const double> d = certificate;
    for (int row = 0; row < problem.m; ++row) {
      double value = 0.0;
      double row_sum = 0.0;
      for (int k = problem.A.row_ptr[row]; k < problem.A.row_ptr[row + 1]; ++k) {
        const int col = problem.A.col_index[k];
        value += problem.A.value[k] * d[col];
        row_sum += std::abs(problem.A.value[k]);
      }
      ad[row] = value;
      equation_relative = std::max(equation_relative, std::abs(value) /
                                   std::max(1.0, row_sum * std::abs(d[row < problem.n ? row : 0])));
    }
    double equation_abs = inf_norm(ad);
    double a_d_scale = 1.0;
    for (int row = 0; row < problem.m; ++row) {
      double row_sum = 0.0;
      for (int k = problem.A.row_ptr[row]; k < problem.A.row_ptr[row + 1]; ++k) {
        row_sum += std::abs(problem.A.value[k]);
      }
      a_d_scale = std::max(a_d_scale, row_sum * inf_norm(d));
    }
    equation_relative = equation_abs / std::max(1.0, a_d_scale);
    objective = dot_span(problem.c, d);
    const double objective_scale =
        std::max(1.0, inf_norm(problem.c) * inf_norm(d));
    const double cone_violation = maximum_cone_violation(problem, d);
    report.certificate_objective = objective;
    report.certificate_violation =
        std::max(equation_relative,
                 std::max(cone_violation, std::max(0.0, objective / objective_scale)));
    report.valid = equation_relative <= tolerance && cone_violation <= tolerance &&
                   objective / objective_scale < -tolerance;
    report.implied_status = Status::Unbounded;
    report.message = report.valid ? "unbounded ray verified"
                                 : "unbounded ray verification failed";
    return report;
  }

  report.message = "unknown certificate kind";
  return report;
}

struct CertificateSearchResult {
  Status status = Status::NumericalFailure;
  CertificateKind kind = CertificateKind::None;
  std::vector<double> certificate;
  Metrics metrics;
  std::string message;
};

CertificateSearchResult search_infeasibility_ray(const Problem& problem,
                                                 const Options& options) {
  CertificateSearchResult result;
  const int m = problem.m;
  const int n = problem.n;
  const int total_variables = 2 * m + n;
  const int total_rows = n + 1;
  Problem auxiliary;
  auxiliary.n = total_variables;
  auxiliary.m = total_rows;
  auxiliary.c.assign(total_variables, 0.0);
  auxiliary.b.assign(total_rows, 0.0);
  auxiliary.b[n] = -1.0;
  auxiliary.cones.reserve(m + problem.cones.size());
  for (int i = 0; i < m; ++i) {
    auxiliary.cones.push_back({ConeKind::RotatedLorentz, 2 * i, 2});
  }
  for (const ConeSpec& cone : problem.cones) {
    auxiliary.cones.push_back(
        {cone.kind, 2 * m + cone.begin, cone.dimension});
  }
  std::vector<std::vector<std::pair<int, double>>> rows(total_rows);
  for (int row = 0; row < m; ++row) {
    for (int k = problem.A.row_ptr[row]; k < problem.A.row_ptr[row + 1]; ++k) {
      const int coordinate = problem.A.col_index[k];
      const double coefficient = problem.A.value[k];
      rows[coordinate].emplace_back(2 * row, coefficient);
      rows[coordinate].emplace_back(2 * row + 1, -coefficient);
    }
  }
  for (int coordinate = 0; coordinate < n; ++coordinate) {
    rows[coordinate].emplace_back(2 * m + coordinate, -1.0);
  }
  for (int row = 0; row < m; ++row) {
    const double rhs_coefficient = problem.b[row];
    if (rhs_coefficient != 0.0) {
      rows[n].emplace_back(2 * row, rhs_coefficient);
      rows[n].emplace_back(2 * row + 1, -rhs_coefficient);
    }
  }
  auxiliary.A.rows = total_rows;
  auxiliary.A.cols = total_variables;
  auxiliary.A.row_ptr.assign(total_rows + 1, 0);
  for (int row = 0; row < total_rows; ++row) {
    std::sort(rows[row].begin(), rows[row].end(),
              [](const auto& lhs, const auto& rhs) { return lhs.first < rhs.first; });
    for (const auto& entry : rows[row]) {
      auxiliary.A.col_index.push_back(entry.first);
      auxiliary.A.value.push_back(entry.second);
    }
    auxiliary.A.row_ptr[row + 1] = static_cast<int>(auxiliary.A.value.size());
  }

  std::vector<double> auxiliary_b = auxiliary.b;
  std::vector<double> zero_objective(total_variables, 0.0);

  Options auxiliary_options = options;
  auxiliary_options.max_outer_iterations = std::max(30, options.max_outer_iterations);
  auxiliary_options.max_newton_iterations = std::max(12, options.max_newton_iterations);
  CoreSolver solver(std::move(auxiliary), auxiliary_options);
  if (!solver.valid()) {
    result.message = "separator preparation failed: " + solver.prepare_error();
    return result;
  }
  const Status status = solver.run_main(zero_objective, auxiliary_b);
  if (status == Status::Optimal) {
    const std::vector<double>& witness = solver.output().x;
    std::vector<double> y(problem.m, 0.0);
    std::vector<double> z(problem.n, 0.0);
    for (int row = 0; row < problem.m; ++row) {
      y[row] = witness[2 * row] - witness[2 * row + 1];
    }
    for (int coordinate = 0; coordinate < problem.n; ++coordinate) {
      z[coordinate] = witness[2 * problem.m + coordinate];
    }
    const double objective = dot_span(problem.b, y);
    if (std::isfinite(objective) && objective < 0.0) {
      const double scale = -1.0 / objective;
      if (std::isfinite(scale)) {
        std::vector<double> certificate(problem.m + problem.n, 0.0);
        for (int row = 0; row < problem.m; ++row) {
          certificate[row] = y[row] * scale;
        }
        for (int coordinate = 0; coordinate < problem.n; ++coordinate) {
          certificate[problem.m + coordinate] = z[coordinate] * scale;
        }
        VerificationReport check =
            verify_certificate(problem, CertificateKind::InfeasibleDualRay,
                               certificate, options.tolerance);
        if (check.valid) {
          result.status = Status::Infeasible;
          result.kind = CertificateKind::InfeasibleDualRay;
          result.certificate = std::move(certificate);
          result.metrics.certificate_violation = check.certificate_violation;
          result.metrics.certificate_objective = check.certificate_objective;
          result.message = check.message;
          return result;
        }
        result.message = "separator witness failed independent verification";
      }
    } else {
      result.message = "separator witness has no negative b*y";
    }
  } else {
    result.message = "separator solve did not converge: " + solver.output().message;
  }
  return result;
}

CertificateSearchResult search_unbounded_ray(const Problem& problem,
                                             const Options& options) {
  CertificateSearchResult result;
  const int n = problem.n;
  const int m = problem.m;
  Problem ray;
  ray.n = n;
  ray.m = m + 1;
  ray.c.assign(n, 0.0);
  ray.b.assign(m + 1, 0.0);
  ray.b[m] = -1.0;
  ray.cones = problem.cones;
  std::vector<std::vector<std::pair<int, double>>> rows(m + 1);
  for (int row = 0; row < m; ++row) {
    for (int k = problem.A.row_ptr[row]; k < problem.A.row_ptr[row + 1]; ++k) {
      rows[row].emplace_back(problem.A.col_index[k], problem.A.value[k]);
    }
  }
  for (int col = 0; col < n; ++col) {
    if (problem.c[col] != 0.0) rows[m].emplace_back(col, problem.c[col]);
  }
  ray.A.rows = m + 1;
  ray.A.cols = n;
  ray.A.row_ptr.assign(m + 2, 0);
  for (int row = 0; row < m + 1; ++row) {
    std::sort(rows[row].begin(), rows[row].end(),
              [](const auto& lhs, const auto& rhs) { return lhs.first < rhs.first; });
    for (const auto& entry : rows[row]) {
      ray.A.col_index.push_back(entry.first);
      ray.A.value.push_back(entry.second);
    }
    ray.A.row_ptr[row + 1] = static_cast<int>(ray.A.value.size());
  }

  std::vector<double> ray_b = ray.b;
  std::vector<double> zero_objective(n, 0.0);
  Options ray_options = options;
  ray_options.max_outer_iterations = std::max(30, options.max_outer_iterations);
  ray_options.max_newton_iterations = std::max(12, options.max_newton_iterations);
  CoreSolver solver(std::move(ray), ray_options);
  if (!solver.valid()) {
    result.message = "ray preparation failed: " + solver.prepare_error();
    return result;
  }
  const Status status = solver.run_main(zero_objective, ray_b);
  if (status == Status::Optimal) {
    std::vector<double> direction = solver.output().x;
    const double objective = dot_span(problem.c, direction);
    if (std::isfinite(objective) && objective < 0.0) {
      const double scale = -1.0 / objective;
      if (std::isfinite(scale)) {
        for (double& value : direction) value *= scale;
        VerificationReport check = verify_certificate(
            problem, CertificateKind::UnboundedPrimalRay, direction, options.tolerance);
        if (check.valid) {
          result.status = Status::Unbounded;
          result.kind = CertificateKind::UnboundedPrimalRay;
          result.certificate = std::move(direction);
          result.metrics.certificate_violation = check.certificate_violation;
          result.metrics.certificate_objective = check.certificate_objective;
          result.message = check.message;
          return result;
        }
        result.message = "ray witness failed independent verification";
      }
    } else {
      result.message = "ray witness has no negative c*d";
    }
  } else {
    result.message = "ray solve did not converge: " + solver.output().message;
  }
  return result;
}

CertificateSearchResult find_certificate(const Problem& problem,
                                         const Options& options) {
  CertificateSearchResult infeasible = search_infeasibility_ray(problem, options);
  if (infeasible.status == Status::Infeasible) return infeasible;
  CertificateSearchResult unbounded = search_unbounded_ray(problem, options);
  if (unbounded.status == Status::Unbounded) return unbounded;
  if (infeasible.message.empty()) infeasible.message = unbounded.message;
  else if (!unbounded.message.empty()) infeasible.message += " | " + unbounded.message;
  return infeasible;
}

class Solver::Impl {
public:
  Problem problem;
  Options options;
  std::unique_ptr<CoreSolver> core;
  Status status = Status::NotConfigured;
  CertificateKind certificate_kind = CertificateKind::None;
  std::string message;
  Metrics metrics;
  std::vector<double> certificate_override;
  bool configured = false;
};

Solver::Solver() : impl_(std::make_unique<Impl>()) {}

Solver::Solver(const Problem& problem, Options options) : Solver() {
  configure(problem, options);
}

Solver::~Solver() = default;
Solver::Solver(Solver&&) noexcept = default;
Solver& Solver::operator=(Solver&&) noexcept = default;

Status Solver::configure(const Problem& problem, Options options) {
  auto impl = std::make_unique<Impl>();
  std::string error;
  if (!validate_problem_impl(problem, &error)) {
    impl->status = Status::InvalidInput;
    impl->message = error;
    impl_ = std::move(impl);
    return Status::InvalidInput;
  }
  impl->problem = problem;
  impl->options = options;
  impl->core = std::make_unique<CoreSolver>(problem, options);
  if (!impl->core->valid()) {
    impl->status = Status::InvalidInput;
    impl->message = impl->core->prepare_error();
    impl_ = std::move(impl);
    return Status::InvalidInput;
  }
  impl->configured = true;
  impl->status = Status::NotConfigured;
  impl->message = "configured";
  impl_ = std::move(impl);
  return Status::Optimal;
}

Status Solver::solve(std::span<const double> c, std::span<const double> b) {
  if (!impl_ || !impl_->configured || !impl_->core) {
    return Status::InvalidInput;
  }
  CoreSolver& core = *impl_->core;
  const Status main_status = core.run_main(c, b);
  const CoreOutput& output = core.output();
  impl_->metrics = output.metrics;
  impl_->message = output.message;
  impl_->certificate_kind = output.certificate_kind;
  impl_->certificate_override.clear();

  if (main_status == Status::Optimal) {
    impl_->status = Status::Optimal;
    return Status::Optimal;
  }
  if (main_status == Status::Infeasible || main_status == Status::Unbounded) {
    impl_->status = main_status;
    impl_->certificate_kind = output.certificate_kind;
    return main_status;
  }

  if (impl_->options.enable_certificates) {
    CertificateSearchResult certificate =
        find_certificate(impl_->problem, impl_->options);
    if (certificate.status == Status::Infeasible ||
        certificate.status == Status::Unbounded) {
      impl_->status = certificate.status;
      impl_->certificate_kind = certificate.kind;
      impl_->certificate_override = std::move(certificate.certificate);
      impl_->metrics.certificate_violation = certificate.metrics.certificate_violation;
      impl_->metrics.certificate_objective = certificate.metrics.certificate_objective;
      impl_->message = certificate.message;
      return certificate.status;
    }
    if (!certificate.message.empty()) {
      impl_->message += " | certificate search: " + certificate.message;
    }
  }
  impl_->status = Status::NumericalFailure;
  return Status::NumericalFailure;
}

Status Solver::solve(const Problem& problem) {
  return solve(problem.c, problem.b);
}

Status Solver::status() const noexcept {
  return impl_ ? impl_->status : Status::InvalidInput;
}

CertificateKind Solver::certificate_kind() const noexcept {
  return impl_ ? impl_->certificate_kind : CertificateKind::None;
}

const Metrics& Solver::metrics() const noexcept {
  static const Metrics empty_metrics;
  return impl_ ? impl_->metrics : empty_metrics;
}

const std::string& Solver::message() const {
  static const std::string empty_message;
  return impl_ ? impl_->message : empty_message;
}

std::span<const double> Solver::x() const noexcept {
  if (!impl_ || !impl_->core) return {};
  return impl_->core->output().x;
}

std::span<const double> Solver::y() const noexcept {
  if (!impl_ || !impl_->core) return {};
  return impl_->core->output().y;
}

std::span<const double> Solver::z() const noexcept {
  if (!impl_ || !impl_->core) return {};
  return impl_->core->output().z;
}

std::span<const double> Solver::certificate() const noexcept {
  if (!impl_) return {};
  if (!impl_->certificate_override.empty()) return impl_->certificate_override;
  if (impl_->core) return impl_->core->output().certificate;
  return {};
}

const std::vector<double>& Solver::x_vector() const {
  static const std::vector<double> empty;
  return impl_ && impl_->core ? impl_->core->output().x : empty;
}

const std::vector<double>& Solver::y_vector() const {
  static const std::vector<double> empty;
  return impl_ && impl_->core ? impl_->core->output().y : empty;
}

const std::vector<double>& Solver::z_vector() const {
  static const std::vector<double> empty;
  return impl_ && impl_->core ? impl_->core->output().z : empty;
}

const std::vector<double>& Solver::certificate_vector() const {
  static const std::vector<double> empty;
  if (!impl_) return empty;
  if (!impl_->certificate_override.empty()) return impl_->certificate_override;
  if (impl_->core) return impl_->core->output().certificate;
  return empty;
}

}  // namespace gsb::socp
