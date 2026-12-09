#include "boxqp/box_qp.hpp"
#include "box_qp_core.hpp"

#include <cstring>
#include <memory>
#include <new>

namespace boxqp {

const char* status_name(Status s) noexcept {
  switch (s) {
    case Status::Solved: return "Solved";
    case Status::MaxIterations: return "MaxIterations";
    case Status::Unbounded: return "Unbounded";
    case Status::InvalidBounds: return "InvalidBounds";
    case Status::InvalidIndex: return "InvalidIndex";
    case Status::InvalidNumerics: return "InvalidNumerics";
    case Status::AsymmetricMatrix: return "AsymmetricMatrix";
    case Status::NotPositiveSemidefinite: return "NotPositiveSemidefinite";
    case Status::Singular: return "Singular";
    case Status::InternalError: return "InternalError";
  }
  return "Unknown";
}

const char* status_message(Status s) noexcept {
  switch (s) {
    case Status::Solved: return "optimal solution found";
    case Status::MaxIterations: return "iteration budget exhausted before tolerance";
    case Status::Unbounded: return "objective is unbounded below";
    case Status::InvalidBounds: return "lower bound exceeds upper bound";
    case Status::InvalidIndex: return "CSR index or pointer is invalid";
    case Status::InvalidNumerics: return "input contains NaN or non-finite values";
    case Status::AsymmetricMatrix: return "matrix is not symmetric";
    case Status::NotPositiveSemidefinite:
      return "matrix is symmetric but not positive semidefinite";
    case Status::Singular: return "singular matrix prevented a reliable solve";
    case Status::InternalError: return "internal solver error";
  }
  return "unknown status";
}

Result solve(const Problem& problem, const double* c, const Options& options) {
  Solver solver(problem, options);
  if (solver.setup_status() != Status::Solved) {
    Result r;
    r.status = solver.setup_status();
    r.message = solver.setup_message();
    return r;
  }
  return solver.solve(c);
}

struct Solver::Impl {
  std::unique_ptr<core::BatchCore> core;
  Options options;
  Impl(const Problem& p, const Options& o) : options(o) {
    core = std::make_unique<core::BatchCore>(p, o);
  }
};

Solver::Solver(const Problem& problem, const Options& options)
    : impl_(new Impl(problem, options)) {}

Solver::~Solver() { delete impl_; }

Solver::Solver(Solver&& other) noexcept : impl_(other.impl_) {
  other.impl_ = nullptr;
}

Solver& Solver::operator=(Solver&& other) noexcept {
  if (this != &other) {
    delete impl_;
    impl_ = other.impl_;
    other.impl_ = nullptr;
  }
  return *this;
}

Status Solver::setup_status() const noexcept {
  return impl_ && impl_->core ? impl_->core->setup_status
                              : Status::InternalError;
}

const std::string& Solver::setup_message() const noexcept {
  static const std::string empty;
  return impl_ && impl_->core ? impl_->core->setup_message : empty;
}

Result Solver::solve(const double* c) {
  if (!impl_ || !impl_->core) {
    Result r;
    r.status = Status::InternalError;
    r.message = "solver handle is invalid";
    return r;
  }
  return impl_->core->solve_one(c);
}

std::vector<Result> Solver::solve_batch(const double* c_block, int rhs_count,
                                        int c_stride, int x_stride) {
  std::vector<Result> results;
  if (rhs_count <= 0) return results;
  const int n = impl_ && impl_->core ? impl_->core->n : 0;
  if (c_stride == 0) c_stride = n;
  if (x_stride == 0) x_stride = n;
  results.resize(rhs_count);
  for (int k = 0; k < rhs_count; ++k)
    results[k] = solve(c_block + static_cast<size_t>(k) * c_stride);
  (void)x_stride; // output vectors live in Result; stride is for ABI callers
  return results;
}

long long Solver::total_active_iterations() const noexcept {
  return impl_ && impl_->core ? impl_->core->total_iterations : 0;
}

long long Solver::total_factorizations() const noexcept {
  return impl_ && impl_->core ? impl_->core->total_factorizations : 0;
}

double Solver::setup_time_ms() const noexcept {
  return impl_ && impl_->core ? impl_->core->setup_time_ms : 0.0;
}

double Solver::total_solve_time_ms() const noexcept {
  return impl_ && impl_->core ? impl_->core->total_solve_ms : 0.0;
}

// ---------------------------------------------------------------------------
// C ABI
// ---------------------------------------------------------------------------
extern "C" {

struct boxqp_handle {
  std::unique_ptr<Solver> solver;
  int n = 0;
};

int boxqp_create(int n, int nnz, const int* row_ptr, const int* col_idx,
                 const double* h_value, const double* lower,
                 const double* upper, int storage,
                 const boxqp_options_c* options, boxqp_handle** out_handle) {
  if (out_handle == nullptr) return static_cast<int>(Status::InvalidIndex);
  *out_handle = nullptr;
  Problem p;
  p.n = n;
  p.nnz = nnz;
  p.row_ptr = reinterpret_cast<const std::int32_t*>(row_ptr);
  p.col_idx = reinterpret_cast<const std::int32_t*>(col_idx);
  p.h_value = h_value;
  p.lower = lower;
  p.upper = upper;
  p.storage = static_cast<MatrixStorage>(storage);
  Options opt;
  if (options != nullptr) {
    if (options->residual_tol > 0.0) opt.residual_tol = options->residual_tol;
    if (options->objective_tol > 0.0) opt.objective_tol = options->objective_tol;
    if (options->max_active_iterations > 0)
      opt.max_active_iterations = options->max_active_iterations;
    if (options->max_refinement >= 0) opt.max_refinement = options->max_refinement;
    if (options->pivot_tol > 0.0) opt.pivot_tol = options->pivot_tol;
    if (options->ordering == 0 || options->ordering == 1)
      opt.ordering = options->ordering;
    opt.storage = static_cast<MatrixStorage>(options->storage);
    opt.strict_polish = options->strict_polish != 0;
    opt.verbose = options->verbose != 0;
  }
  try {
    auto* handle = new boxqp_handle();
    handle->n = n;
    handle->solver = std::make_unique<Solver>(p, opt);
    const Status st = handle->solver->setup_status();
    if (st != Status::Solved) {
      delete handle;
      return static_cast<int>(st);
    }
    *out_handle = handle;
    return static_cast<int>(Status::Solved);
  } catch (const std::bad_alloc&) {
    return static_cast<int>(Status::InternalError);
  } catch (...) {
    return static_cast<int>(Status::InternalError);
  }
}

int boxqp_solve(boxqp_handle* handle, const double* c, double* x_out,
                boxqp_result_c* info) {
  if (handle == nullptr || handle->solver == nullptr || c == nullptr ||
      x_out == nullptr)
    return static_cast<int>(Status::InvalidIndex);
  Result r = handle->solver->solve(c);
  const int n = handle->n;
  if (r.x.size() == static_cast<size_t>(n)) {
    std::memcpy(x_out, r.x.data(), static_cast<size_t>(n) * sizeof(double));
  } else {
    for (int i = 0; i < n; ++i) x_out[i] = 0.0;
  }
  if (info != nullptr) {
    info->status = static_cast<int>(r.status);
    info->objective = r.objective;
    info->residual_inf = r.residual_inf;
    info->residual_l2 = r.residual_l2;
    info->residual_rel = r.residual_rel;
    info->fixed_count = r.fixed_count;
    info->lower_active_count = r.lower_active_count;
    info->upper_active_count = r.upper_active_count;
    info->free_count = r.free_count;
    info->active_iterations = r.active_iterations;
    info->factorizations = r.factorizations;
    info->solve_time_ms = r.solve_time_ms;
  }
  return static_cast<int>(r.status);
}

void boxqp_destroy(boxqp_handle* handle) { delete handle; }

const char* boxqp_status_name(int status) {
  return boxqp::status_name(static_cast<boxqp::Status>(status));
}

const char* boxqp_status_message(int status) {
  return boxqp::status_message(static_cast<boxqp::Status>(status));
}

} // extern "C"

} // namespace boxqp
