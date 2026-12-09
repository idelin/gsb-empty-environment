// BoxQP: high-performance embeddable sparse box-constrained QP solver.
//
// Solves, for a fixed sparse symmetric matrix H and box bounds l <= x <= u:
//
//     min_x  f(x) = 0.5 * x^T H x + c^T x
//     s.t.   l_i <= x_i <= u_i,  i = 0 .. n-1
//
// H is expected to be symmetric positive semidefinite (typically strongly
// ill-conditioned positive definite).  The same H and bounds can be reused
// for a sequence of different linear terms c through the batch `Solver`
// object, which amortizes validation, scaling, ordering and factorization
// work and warm-starts every RHS from the previous solution.
//
// The library is standard C++17, has no third-party dependencies and is
// single-threaded (one core).  All indices are zero based.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#if defined(_WIN32) && defined(BOXQP_SHARED_BUILD)
#  define BOXQP_API __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#  define BOXQP_API __attribute__((visibility("default")))
#else
#  define BOXQP_API
#endif

namespace boxqp {

// Storage convention of the CSR matrix supplied in `Problem`.
enum class MatrixStorage : int {
  // Automatically detect full symmetric storage vs. a single triangle.
  Auto = 0,
  // Every stored entry is present (both triangles); the matrix must be
  // symmetric (tiny round-off asymmetry is symmetrized).
  Full = 1,
  // Only the lower triangle plus diagonal is stored (row >= column).
  Lower = 2,
  // Only the upper triangle plus diagonal is stored (row <= column).
  Upper = 3,
};

// Distinct, machine-checkable outcomes.  Error classes are never silently
// turned into a "solution".
enum class Status : int {
  Solved = 0,                  // optimum found and all tolerances met
  MaxIterations = 1,           // iteration budget exhausted; best feasible x returned
  Unbounded = 2,               // objective is unbounded below on the box
  InvalidBounds = 3,           // some l_i > u_i
  InvalidIndex = 4,            // CSR pointers/indices out of range or malformed
  InvalidNumerics = 5,         // NaN / non-finite H or c, or NaN bounds
  AsymmetricMatrix = 6,        // supplied full matrix is not symmetric
  NotPositiveSemidefinite = 7, // symmetric H is indefinite / negative definite
  Singular = 8,                // singular H prevented a reliable decision
  InternalError = 9,           // unexpected internal failure
};

const char* status_name(Status s) noexcept;
const char* status_message(Status s) noexcept;

struct Options {
  // Acceptance threshold for the raw projected first-order residual
  //   r = x - projection_[l,u](x - (H x + c))
  // measured in the ORIGINAL (unscaled) coordinates, infinity norm.
  // The solver polishes far below this value; 1e-11 is the contract bar.
  double residual_tol = 1e-11;

  // Target relative objective gap used by internal cross checks.
  double objective_tol = 1e-12;

  // Maximum number of active-set (semismooth Newton) iterations per RHS.
  int max_active_iterations = 120;

  // Maximum long-double iterative-refinement passes for the final face solve.
  int max_refinement = 10;

  // Relative pivot threshold for rank / PSD / singularity decisions.
  double pivot_tol = 1e-12;

  // Ordering: 0 = natural, 1 = greedy minimum degree (recommended).
  int ordering = 1;

  // Matrix triangle convention (Auto detects reciprocity).
  MatrixStorage storage = MatrixStorage::Auto;

  // If true, run an independent high-precision KKT audit and extra polish.
  bool strict_polish = true;

  // Print a short diagnostic line per RHS to stderr (default off).
  bool verbose = false;
};

// Non-owning description of one QP instance.  All pointers must remain valid
// for the duration of the Solver / solve call.  Bounds use +/-INFINITY for
// one-sided / unconstrained coordinates; NaN is rejected.  l_i == u_i is a
// fixed variable and is handled exactly.
struct Problem {
  int n = 0;
  int nnz = 0;
  const std::int32_t* row_ptr = nullptr; // length n+1, row_ptr[0] == 0
  const std::int32_t* col_idx = nullptr; // length nnz, entries in [0,n)
  const double* h_value = nullptr;       // length nnz, all finite
  const double* lower = nullptr;         // length n, finite or -INFINITY
  const double* upper = nullptr;         // length n, finite or +INFINITY
  MatrixStorage storage = MatrixStorage::Auto;
};

struct Result {
  Status status = Status::InternalError;
  std::string message;

  // Optimal (or best-effort) solution, length n, guaranteed feasible:
  // lower[i] <= x[i] <= upper[i] bitwise after the final projection.
  std::vector<double> x;

  // f(x) = 0.5 x^T H x + c^T x evaluated in long double then narrowed.
  double objective = 0.0;

  // Projected first-order residual diagnostics in original coordinates.
  double residual_inf = 0.0; // max_i |r_i|
  double residual_l2 = 0.0;   // sqrt(sum_i r_i^2)
  double residual_rel = 0.0; // residual_inf / max(1, ||Hx+c||_inf)

  // Active-set composition at the returned solution.
  int fixed_count = 0;
  int lower_active_count = 0;
  int upper_active_count = 0;
  int free_count = 0;

  // Work counters / timing (milliseconds, wall clock, this RHS only).
  int active_iterations = 0;
  int factorizations = 0;
  double solve_time_ms = 0.0;

  // Convenience: true when status == Solved and residual below contract.
  bool ok() const noexcept { return status == Status::Solved; }
};

// One-shot convenience: validates, builds a solver, solves one RHS.
Result solve(const Problem& problem, const double* c,
             const Options& options = Options{});

// Batch solver: construct once for (H, l, u), then solve many linear terms
// with shared preprocessing and warm starts.  This is the high-performance
// entry point for the 24-RHS workload.
class Solver {
public:
  Solver(const Problem& problem, const Options& options = Options{});
  ~Solver();

  Solver(const Solver&) = delete;
  Solver& operator=(const Solver&) = delete;
  Solver(Solver&&) noexcept;
  Solver& operator=(Solver&&) noexcept;

  // Setup outcome (validation / symmetry / PSD / scaling / ordering).
  Status setup_status() const noexcept;
  const std::string& setup_message() const noexcept;

  // Solve one linear term.  `c` must point to n finite doubles.
  Result solve(const double* c);

  // Solve `rhs_count` RHS stored contiguously with stride `c_stride`
  // (defaults to n).  Output x is written with stride `x_stride`
  // (defaults to n); returns one Result per RHS.
  std::vector<Result> solve_batch(const double* c_block, int rhs_count,
                                  int c_stride = 0, int x_stride = 0);

  // Cumulative counters across all solve() calls.
  long long total_active_iterations() const noexcept;
  long long total_factorizations() const noexcept;
  double setup_time_ms() const noexcept;
  double total_solve_time_ms() const noexcept;

private:
  struct Impl;
  Impl* impl_;
};

// ---------------------------------------------------------------------------
// C ABI for embedding from other languages / hosts (dlopen + ctypes etc.).
// All functions return boxqp_status code (see boxqp::Status values).
// ---------------------------------------------------------------------------
#ifdef __cplusplus
extern "C" {
#endif

typedef struct boxqp_options_c {
  double residual_tol;
  double objective_tol;
  int max_active_iterations;
  int max_refinement;
  double pivot_tol;
  int ordering;
  int storage;   // boxqp::MatrixStorage
  int strict_polish;
  int verbose;
} boxqp_options_c;

typedef struct boxqp_result_c {
  int status;
  double objective;
  double residual_inf;
  double residual_l2;
  double residual_rel;
  int fixed_count;
  int lower_active_count;
  int upper_active_count;
  int free_count;
  int active_iterations;
  int factorizations;
  double solve_time_ms;
} boxqp_result_c;

typedef struct boxqp_handle boxqp_handle;

// Create a batch handle.  On success *out_handle is non-null and the setup
// status is returned; on validation error returns the Status code and sets
// *out_handle to null.  `options` may be null (defaults).
BOXQP_API int boxqp_create(int n, int nnz, const int* row_ptr, const int* col_idx,
                 const double* h_value, const double* lower,
                 const double* upper, int storage,
                 const boxqp_options_c* options, boxqp_handle** out_handle);

// Solve one RHS.  x_out must have room for n doubles; info may be null.
// Returns the same status as info->status (and boxqp::Status::Solved on ok).
BOXQP_API int boxqp_solve(boxqp_handle* handle, const double* c, double* x_out,
                boxqp_result_c* info);

// Destroy a handle (null safe).
BOXQP_API void boxqp_destroy(boxqp_handle* handle);

// Static strings for a status code (null for unknown).
BOXQP_API const char* boxqp_status_name(int status);
BOXQP_API const char* boxqp_status_message(int status);

#ifdef __cplusplus
} // extern "C"
#endif

} // namespace boxqp
