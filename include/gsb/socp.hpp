#pragma once

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace gsb::socp {

enum class Status : int {
  Optimal = 0,
  Infeasible = 1,
  Unbounded = 2,
  InvalidInput = 3,
  NumericalFailure = 4,
  NotConfigured = 5
};

enum class ConeKind : int {
  Lorentz = 0,
  RotatedLorentz = 1
};

enum class CertificateKind : int {
  None = 0,
  InfeasibleDualRay = 1,
  UnboundedPrimalRay = 2
};

struct ConeSpec {
  ConeKind kind = ConeKind::Lorentz;
  int begin = 0;
  int dimension = 0;
};

struct SparseMatrix {
  int rows = 0;
  int cols = 0;
  std::vector<int> row_ptr;
  std::vector<int> col_index;
  std::vector<double> value;
};

struct Problem {
  int n = 0;
  int m = 0;
  std::vector<double> c;
  SparseMatrix A;
  std::vector<double> b;
  std::vector<ConeSpec> cones;
};

struct Options {
  double tolerance = 1.0e-11;
  int max_outer_iterations = 60;
  int max_newton_iterations = 18;
  int refinement_passes = 3;
  bool use_direct_cholesky = true;
  bool enable_certificates = true;
  bool verbose = false;
};

struct Metrics {
  Status status = Status::InvalidInput;
  int outer_iterations = 0;
  int newton_iterations = 0;
  int factorizations = 0;
  int refinement_passes_used = 0;
  double solve_seconds = 0.0;

  double primal_eq_abs = 0.0;
  double primal_eq_rel = 0.0;
  double dual_eq_abs = 0.0;
  double dual_eq_rel = 0.0;
  double primal_cone_violation = 0.0;
  double dual_cone_violation = 0.0;
  double complementarity_gap = 0.0;
  double objective_gap_rel = 0.0;
  double certificate_violation = 0.0;
  double certificate_objective = 0.0;
};

struct VerificationReport {
  bool valid = false;
  Status implied_status = Status::NumericalFailure;
  double primal_eq_rel = 0.0;
  double dual_eq_rel = 0.0;
  double primal_cone_violation = 0.0;
  double dual_cone_violation = 0.0;
  double objective_gap_rel = 0.0;
  double certificate_violation = 0.0;
  double certificate_objective = 0.0;
  std::string message;
};

const char* status_name(Status status) noexcept;
const char* certificate_name(CertificateKind kind) noexcept;

bool validate_problem(const Problem& problem, std::string* error = nullptr);

VerificationReport verify_solution(const Problem& problem,
                                   std::span<const double> x,
                                   std::span<const double> y,
                                   std::span<const double> z,
                                   double tolerance = 1.0e-11);

VerificationReport verify_certificate(const Problem& problem,
                                      CertificateKind kind,
                                      std::span<const double> certificate,
                                      double tolerance = 1.0e-11);

class Solver {
public:
  Solver();
  explicit Solver(const Problem& problem, Options options = Options{});
  ~Solver();

  Solver(const Solver&) = delete;
  Solver& operator=(const Solver&) = delete;
  Solver(Solver&& other) noexcept;
  Solver& operator=(Solver&& other) noexcept;

  Status configure(const Problem& problem, Options options = Options{});
  Status solve(std::span<const double> c, std::span<const double> b);
  Status solve(const Problem& problem);

  Status status() const noexcept;
  CertificateKind certificate_kind() const noexcept;
  const Metrics& metrics() const noexcept;
  const std::string& message() const;

  std::span<const double> x() const noexcept;
  std::span<const double> y() const noexcept;
  std::span<const double> z() const noexcept;
  std::span<const double> certificate() const noexcept;

  const std::vector<double>& x_vector() const;
  const std::vector<double>& y_vector() const;
  const std::vector<double>& z_vector() const;
  const std::vector<double>& certificate_vector() const;

private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace gsb::socp
