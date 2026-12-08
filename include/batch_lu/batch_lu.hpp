#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

namespace batch_lu {

namespace detail {
struct WorkspaceAccess;
}

// Per-equation diagnostic. A non-zero value always means that the supplied
// solution buffer must not be treated as a valid solution.
enum class Status : std::uint8_t {
  ok = 0,
  zero_matrix = 1,
  singular = 2,
  invalid_argument = 3,
  non_finite = 4,
  residual_failure = 5,
};

const char* status_name(Status status) noexcept;

// Row-major, possibly padded matrix view. `stride` is measured in doubles.
struct MatrixView {
  const double* data = nullptr;
  int rows = 0;
  int cols = 0;
  int stride = 0;
};

// One A x = b system. For `rhs_count > 1`, RHS column r is stored at
// rhs[i * rhs_stride + r]. The same layout is used by `solution`.
struct Equation {
  MatrixView a{};
  const double* rhs = nullptr;
  double* solution = nullptr;
  int rhs_count = 1;
  int rhs_stride = 1;
};

struct Options {
  bool equilibrate = true;
  int max_refinement_steps = 2;
  double backward_error_target = 1e-13;
};

// All storage used by solve_batch is reserved here, before the batch loop.
// A workspace is intentionally not thread-safe; use one per worker.
class Workspace {
 public:
  explicit Workspace(int max_dimension, int max_rhs = 1);

  Workspace(Workspace&&) noexcept = default;
  Workspace& operator=(Workspace&&) noexcept = default;
  Workspace(const Workspace&) = delete;
  Workspace& operator=(const Workspace&) = delete;

  int max_dimension() const noexcept { return max_dimension_; }
  int max_rhs() const noexcept { return max_rhs_; }

 private:
  friend struct detail::WorkspaceAccess;

  int max_dimension_;
  int max_rhs_;
  std::vector<double> factor_;
  std::vector<double> rhs_work_;
  std::vector<double> correction_;
  std::vector<double> row_scale_;
  std::vector<double> col_scale_;
  std::vector<int> pivots_;
};

struct BatchSummary {
  static constexpr std::size_t no_failure = std::numeric_limits<std::size_t>::max();

  std::size_t total = 0;
  std::size_t solved = 0;
  std::size_t zero_matrices = 0;
  std::size_t singular_matrices = 0;
  std::size_t invalid_equations = 0;
  std::size_t non_finite_equations = 0;
  std::size_t residual_failures = 0;
  std::size_t first_failure_index = no_failure;
  Status first_failure_status = Status::ok;
};

// Persistent worker pool with one preallocated Workspace per lane. The pool is
// created outside the batch loop; solve calls perform no per-matrix heap
// allocation. A worker count of zero selects std::thread::hardware_concurrency().
class BatchExecutor {
 public:
  explicit BatchExecutor(int max_dimension, int max_rhs = 1,
                         int worker_threads = 0);
  ~BatchExecutor();

  BatchExecutor(BatchExecutor&&) = delete;
  BatchExecutor& operator=(BatchExecutor&&) = delete;
  BatchExecutor(const BatchExecutor&) = delete;
  BatchExecutor& operator=(const BatchExecutor&) = delete;

  int worker_threads() const noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  friend BatchSummary solve_batch(BatchExecutor&, const Equation*,
                                  std::size_t, Status*, double*,
                                  const Options&);
};

// Processes every equation independently. Optional arrays, when non-null,
// must contain at least `count` elements and receive one status and one
// componentwise relative backward error per equation.
BatchSummary solve_batch(Workspace& workspace,
                         const Equation* equations,
                         std::size_t count,
                         Status* statuses = nullptr,
                         double* backward_errors = nullptr,
                         const Options& options = Options{}) noexcept;

// max_i |b_i - (A x)_i| / (|b_i| + sum_j |A_ij| |x_j|).
// This is the standard componentwise relative backward error and is stricter
// than the usual normwise residual test.
double componentwise_backward_error(MatrixView a,
                                    const double* rhs,
                                    const double* x,
                                    int rhs_index = 0,
                                    int rhs_stride = 1) noexcept;

BatchSummary solve_batch(BatchExecutor& executor,
                         const Equation* equations,
                         std::size_t count,
                         Status* statuses = nullptr,
                         double* backward_errors = nullptr,
                         const Options& options = Options{}) noexcept;

}  // namespace batch_lu
