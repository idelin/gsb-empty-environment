#include "gsb/socp.hpp"

#include <cmath>
#include <limits>
#include <cstdio>
#include <string>
#include <vector>

using namespace gsb::socp;

namespace {

int failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
  if (!condition) {
    ++failures;
    std::printf("CHECK FAILED: %s at %s:%d\n", expression, file, line);
  }
}

#define CHECK(condition) check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

Problem simple_boundary_problem() {
  Problem problem;
  problem.n = 2;
  problem.m = 1;
  problem.c = {0.0, 1.0};
  problem.b = {1.0};
  problem.A.rows = 1;
  problem.A.cols = 2;
  problem.A.row_ptr = {0, 1};
  problem.A.col_index = {0};
  problem.A.value = {1.0};
  problem.cones.push_back({ConeKind::Lorentz, 0, 2});
  return problem;
}

Options fast_options() {
  Options options;
  options.tolerance = 1.0e-11;
  options.max_outer_iterations = 40;
  options.max_newton_iterations = 12;
  options.refinement_passes = 2;
  return options;
}

void test_validation() {
  Problem valid = simple_boundary_problem();
  std::string error;
  CHECK(validate_problem(valid, &error));

  Problem bad_dimension = valid;
  bad_dimension.cones[0].dimension = 1;
  CHECK(!validate_problem(bad_dimension, &error));

  Problem overlap = valid;
  overlap.cones.push_back({ConeKind::Lorentz, 1, 2});
  CHECK(!validate_problem(overlap, &error));

  Problem gap = valid;
  gap.cones[0].dimension = 1;
  gap.cones.clear();
  gap.cones.push_back({ConeKind::Lorentz, 0, 1});
  gap.cones.push_back({ConeKind::Lorentz, 2, 1});
  CHECK(!validate_problem(gap, &error));

  Problem nonfinite = valid;
  nonfinite.A.value[0] = std::numeric_limits<double>::infinity();
  CHECK(!validate_problem(nonfinite, &error));

  Solver solver(bad_dimension, fast_options());
  CHECK(solver.status() == Status::InvalidInput);
}

void test_simple_boundary_optimal() {
  Problem problem = simple_boundary_problem();
  Solver solver(problem, fast_options());
  const Status status = solver.solve(problem.c, problem.b);
  CHECK(status == Status::Optimal);
  if (status != Status::Optimal) {
    std::printf("message: %s\n", solver.message().c_str());
    return;
  }
  const auto& x = solver.x();
  const auto& y = solver.y();
  const auto& z = solver.z();
  CHECK(x.size() == 2 && y.size() == 1 && z.size() == 2);
  CHECK(std::abs(x[0] - 1.0) < 1.0e-8);
  CHECK(std::abs(x[1] + 1.0) < 1.0e-8);
  CHECK(std::abs(y[0] + 1.0) < 1.0e-8);
  CHECK(std::abs(z[0] - 1.0) < 1.0e-7);
  CHECK(std::abs(z[1] - 1.0) < 1.0e-7);
  VerificationReport report = verify_solution(problem, x, y, z, 1.0e-11);
  CHECK(report.valid);
  if (!report.valid) {
    std::printf("verify: %s pres=%.3e dres=%.3e cx=%.3e cz=%.3e gap=%.3e\n",
                report.message.c_str(), report.primal_eq_rel, report.dual_eq_rel,
                report.primal_cone_violation, report.dual_cone_violation,
                report.objective_gap_rel);
  }
}

void test_zero_objective_and_pure_cone() {
  Problem zero_objective;
  zero_objective.n = 2;
  zero_objective.m = 0;
  zero_objective.c = {0.0, 0.0};
  zero_objective.A.rows = 0;
  zero_objective.A.cols = 2;
  zero_objective.A.row_ptr = {0};
  zero_objective.cones.push_back({ConeKind::Lorentz, 0, 2});
  Solver zero_solver(zero_objective, fast_options());
  CHECK(zero_solver.solve(zero_objective.c, zero_objective.b) == Status::Optimal);
  VerificationReport zero_report = verify_solution(
      zero_objective, zero_solver.x(), zero_solver.y(), zero_solver.z(), 1.0e-11);
  CHECK(zero_report.valid);

  Problem pure_interior_objective = zero_objective;
  pure_interior_objective.c = {1.0, 0.0};
  Solver pure_solver(pure_interior_objective, fast_options());
  CHECK(pure_solver.solve(pure_interior_objective.c,
                          pure_interior_objective.b) == Status::Optimal);
  VerificationReport pure_report = verify_solution(
      pure_interior_objective, pure_solver.x(), pure_solver.y(),
      pure_solver.z(), 1.0e-11);
  CHECK(pure_report.valid);
}

void test_zero_row_infeasibility_certificate() {
  Problem problem;
  problem.n = 2;
  problem.m = 1;
  problem.c = {0.0, 0.0};
  problem.b = {1.0};
  problem.A.rows = 1;
  problem.A.cols = 2;
  problem.A.row_ptr = {0, 0};
  problem.cones.push_back({ConeKind::Lorentz, 0, 2});
  Solver solver(problem, fast_options());
  const Status status = solver.solve(problem.c, problem.b);
  CHECK(status == Status::Infeasible);
  CHECK(solver.certificate_kind() == CertificateKind::InfeasibleDualRay);
  const auto certificate = solver.certificate();
  CHECK(certificate.size() == 3);
  VerificationReport report = verify_certificate(
      problem, CertificateKind::InfeasibleDualRay, certificate, 1.0e-11);
  CHECK(report.valid);
}

void test_unbounded_pure_cone_certificate() {
  Problem problem;
  problem.n = 2;
  problem.m = 0;
  problem.c = {0.0, 1.0};
  problem.A.rows = 0;
  problem.A.cols = 2;
  problem.A.row_ptr = {0};
  problem.cones.push_back({ConeKind::Lorentz, 0, 2});
  Options options = fast_options();
  options.enable_certificates = true;
  Solver solver(problem, options);
  const Status status = solver.solve(problem.c, problem.b);
  CHECK(status == Status::Unbounded);
  CHECK(solver.certificate_kind() == CertificateKind::UnboundedPrimalRay);
  const auto certificate = solver.certificate();
  CHECK(certificate.size() == 2);
  VerificationReport report = verify_certificate(
      problem, CertificateKind::UnboundedPrimalRay, certificate, 1.0e-11);
  CHECK(report.valid);
}

void test_buffer_reuse() {
  Problem first = simple_boundary_problem();
  Solver solver(first, fast_options());
  CHECK(solver.solve(first.c, first.b) == Status::Optimal);

  Problem second = simple_boundary_problem();
  second.c = {1.0, 0.0};
  second.b = {1.0};
  CHECK(solver.solve(second.c, second.b) == Status::Optimal);
  VerificationReport report = verify_solution(
      second, solver.x(), solver.y(), solver.z(), 1.0e-10);
  CHECK(report.valid);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::printf("start validation\n");
  test_validation();
  std::printf("validation done failures=%d\n", failures);
  std::printf("start boundary\n");
  test_simple_boundary_optimal();
  std::printf("boundary done failures=%d\n", failures);
  std::printf("start zero\n");
  test_zero_objective_and_pure_cone();
  std::printf("zero done failures=%d\n", failures);
  std::printf("start zero row cert\n");
  test_zero_row_infeasibility_certificate();
  std::printf("zero row done failures=%d\n", failures);
  std::printf("start unbounded cert\n");
  test_unbounded_pure_cone_certificate();
  std::printf("unbounded done failures=%d\n", failures);
  std::printf("start reuse\n");
  test_buffer_reuse();
  std::printf("reuse done failures=%d\n", failures);
  if (failures == 0) {
    std::printf("all gsb_socp tests passed\n");
    return 0;
  }
  std::printf("%d gsb_socp test check(s) failed\n", failures);
  return 1;
}
