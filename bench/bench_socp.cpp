#include "gsb/socp.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <random>
#include <string>
#include <vector>

using namespace gsb::socp;

namespace {

uint64_t splitmix64(uint64_t& state) {
  uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

double uniform(uint64_t& state, double low, double high) {
  const double unit = static_cast<double>(splitmix64(state) >> 11) *
                      (1.0 / static_cast<double>(1ULL << 53));
  return low + (high - low) * unit;
}

double scaled_value(uint64_t& state) {
  const double exponent = uniform(state, -4.0, 4.0);
  double value = std::pow(10.0, exponent);
  if (splitmix64(state) & 1ULL) value = -value;
  return value;
}

std::vector<double> random_unit_vector(int dimension, uint64_t& state) {
  std::vector<double> result(dimension);
  double norm = 0.0;
  for (double& value : result) {
    value = uniform(state, -1.0, 1.0);
    norm += value * value;
  }
  norm = std::sqrt(std::max(1.0e-300, norm));
  for (double& value : result) value /= norm;
  return result;
}

struct GeneratedBenchmark {
  Problem problem;
  double known_objective = 0.0;
  std::vector<double> x_star;
  std::vector<double> z_star;
};

GeneratedBenchmark generate_benchmark(int n, int m, int target_nnz, uint64_t seed) {
  uint64_t state = seed;
  GeneratedBenchmark generated;
  Problem& problem = generated.problem;
  problem.n = n;
  problem.m = m;
  problem.c.assign(n, 0.0);
  problem.b.assign(m, 0.0);

  std::vector<int> dimensions;
  int cone_sum = 0;
  const int small_cycle[] = {2, 2, 3, 3, 4, 5, 8, 16, 32, 64};
  while (cone_sum < n) {
    int dimension;
    if (static_cast<int>(dimensions.size()) % 251 == 250) {
      dimension = 500;
    } else {
      dimension = small_cycle[dimensions.size() % (sizeof(small_cycle) / sizeof(int))];
      if (splitmix64(state) % 17 == 0) {
        dimension = static_cast<int>(uniform(state, 8.0, 128.0));
      }
    }
    if (cone_sum + dimension > n) {
      dimension = n - cone_sum;
      if (dimension < 2) break;
    }
    dimensions.push_back(dimension);
    cone_sum += dimension;
  }
  if (cone_sum < n) {
    dimensions.back() += n - cone_sum;
    cone_sum = n;
  }

  int variable_begin = 0;
  for (int ci = 0; ci < static_cast<int>(dimensions.size()); ++ci) {
    const int dimension = dimensions[ci];
    const ConeKind kind = (ci % 3 == 1) ? ConeKind::RotatedLorentz : ConeKind::Lorentz;
    problem.cones.push_back({kind, variable_begin, dimension});
    variable_begin += dimension;
  }

  problem.A.rows = m;
  problem.A.cols = n;
  problem.A.row_ptr.assign(m + 1, 0);
  const int entries_per_row = std::max(1, target_nnz / m);
  for (int row = 0; row < m; ++row) {
    const int center = static_cast<int>(static_cast<long long>(row) * n / m);
    std::vector<int> columns;
    columns.reserve(entries_per_row);
    int attempts = 0;
    while (static_cast<int>(columns.size()) < entries_per_row && attempts < entries_per_row * 20) {
      ++attempts;
      const int narrow_window = std::getenv("GSB_BENCH_NARROW") != nullptr;
      const int window = narrow_window ? 12 : 96 + (row % 7) * 16;
      int column = center + static_cast<int>(uniform(state, -window, window + 1));
      column = std::max(0, std::min(n - 1, column));
      if (std::find(columns.begin(), columns.end(), column) == columns.end()) {
        columns.push_back(column);
      }
    }
    std::sort(columns.begin(), columns.end());
    for (int column : columns) {
      problem.A.col_index.push_back(column);
      problem.A.value.push_back(scaled_value(state));
    }
    problem.A.row_ptr[row + 1] = static_cast<int>(problem.A.value.size());
  }

  generated.x_star.assign(n, 0.0);
  generated.z_star.assign(n, 0.0);
  std::vector<double> y_star(m);
  for (double& value : y_star) value = uniform(state, -2.0, 2.0);

  for (const ConeSpec& cone : problem.cones) {
    const int b = cone.begin;
    const int d = cone.dimension;
    const bool narrow = std::getenv("GSB_BENCH_NARROW") != nullptr;
    const double x_scale = narrow ? 1.0 : std::pow(10.0, uniform(state, -2.0, 2.0));
    const double z_scale = narrow ? 1.0 : std::pow(10.0, uniform(state, -2.0, 2.0));
    const std::vector<double> direction = random_unit_vector(d - 1, state);
    std::vector<double> canonical_x(d, 0.0);
    std::vector<double> canonical_z(d, 0.0);
    canonical_x[0] = x_scale;
    canonical_z[0] = z_scale;
    for (int k = 1; k < d; ++k) {
      canonical_x[k] = x_scale * direction[k - 1];
      canonical_z[k] = -z_scale * direction[k - 1];
    }
    if (cone.kind == ConeKind::Lorentz) {
      for (int k = 0; k < d; ++k) {
        generated.x_star[b + k] = canonical_x[k];
        generated.z_star[b + k] = canonical_z[k];
      }
    } else {
      const double isqrt2 = 0.7071067811865475244;
      generated.x_star[b] = (canonical_x[0] + canonical_x[1]) * isqrt2;
      generated.x_star[b + 1] = (canonical_x[0] - canonical_x[1]) * isqrt2;
      generated.z_star[b] = (canonical_z[0] + canonical_z[1]) * isqrt2;
      generated.z_star[b + 1] = (canonical_z[0] - canonical_z[1]) * isqrt2;
      for (int k = 2; k < d; ++k) {
        generated.x_star[b + k] = canonical_x[k];
        generated.z_star[b + k] = canonical_z[k];
      }
    }
  }

  for (int row = 0; row < m; ++row) {
    double rhs = 0.0;
    for (int k = problem.A.row_ptr[row]; k < problem.A.row_ptr[row + 1]; ++k) {
      rhs += problem.A.value[k] * generated.x_star[problem.A.col_index[k]];
    }
    problem.b[row] = rhs;
  }
  std::vector<double> at_y(n, 0.0);
  for (int row = 0; row < m; ++row) {
    for (int k = problem.A.row_ptr[row]; k < problem.A.row_ptr[row + 1]; ++k) {
      at_y[problem.A.col_index[k]] += problem.A.value[k] * y_star[row];
    }
  }
  for (int j = 0; j < n; ++j) problem.c[j] = at_y[j] + generated.z_star[j];
  generated.known_objective = std::inner_product(problem.c.begin(), problem.c.end(),
                                                 generated.x_star.begin(), 0.0);
  return generated;
}

double now_ms() {
  return std::chrono::duration<double, std::milli>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  int n = argc > 1 ? std::atoi(argv[1]) : 50000;
  int m = argc > 2 ? std::atoi(argv[2]) : 20000;
  int target_nnz = argc > 3 ? std::atoi(argv[3]) : 500000;
  int repeats = argc > 4 ? std::atoi(argv[4]) : 5;
  uint64_t seed = argc > 5 ? std::strtoull(argv[5], nullptr, 10) : 20261209ULL;

  GeneratedBenchmark data = generate_benchmark(n, m, target_nnz, seed);
  Problem& problem = data.problem;
  std::printf("benchmark n=%d m=%d nnz=%zu cones=%zu seed=%llu known_obj=%.17g\n",
              n, m, problem.A.value.size(), problem.cones.size(),
              static_cast<unsigned long long>(seed), data.known_objective);

  std::string validation_error;
  if (!validate_problem(problem, &validation_error)) {
    std::printf("INVALID PROBLEM: %s\n", validation_error.c_str());
    return 2;
  }

  Options options;
  options.tolerance = 1.0e-11;
  options.max_outer_iterations = 40;
  options.max_newton_iterations = 10;
  options.refinement_passes = 1;
  options.enable_certificates = false;
  if (const char* value = std::getenv("GSB_BENCH_OUTER")) {
    options.max_outer_iterations = std::atoi(value);
  }
  if (const char* value = std::getenv("GSB_BENCH_NEWTON")) {
    options.max_newton_iterations = std::atoi(value);
  }
  if (const char* value = std::getenv("GSB_BENCH_REFINE")) {
    options.refinement_passes = std::atoi(value);
  }

  Solver solver(problem, options);
  double warm_start = now_ms();
  Status warm_status = solver.solve(problem.c, problem.b);
  warm_start = now_ms() - warm_start;
  const Metrics& warm_metrics = solver.metrics();
  std::printf("warm status=%s time_ms=%.3f iters=%d/%d factors=%d\n",
              status_name(warm_status), warm_start, warm_metrics.outer_iterations,
              warm_metrics.newton_iterations, warm_metrics.factorizations);
  std::printf("warm metrics pre-verify: pres=%.3e dres=%.3e cx=%.3e cz=%.3e gap=%.3e\n",
              warm_metrics.primal_eq_rel, warm_metrics.dual_eq_rel,
              warm_metrics.primal_cone_violation, warm_metrics.dual_cone_violation,
              warm_metrics.objective_gap_rel);

  std::vector<double> timings;
  Status last_status = warm_status;
  for (int repeat = 0; repeat < repeats; ++repeat) {
    const double start = now_ms();
    last_status = solver.solve(problem.c, problem.b);
    const double elapsed = now_ms() - start;
    timings.push_back(elapsed);
    const Metrics& metrics = solver.metrics();
    std::printf("repeat %d status=%s time_ms=%.3f outer=%d newton=%d factors=%d "
                "pres=%.3e dres=%.3e cx=%.3e cz=%.3e gap=%.3e certV=%.3e\n",
                repeat, status_name(last_status), elapsed, metrics.outer_iterations,
                metrics.newton_iterations, metrics.factorizations,
                metrics.primal_eq_rel, metrics.dual_eq_rel,
                metrics.primal_cone_violation, metrics.dual_cone_violation,
                metrics.objective_gap_rel, metrics.certificate_violation);
  }
  std::sort(timings.begin(), timings.end());
  std::printf("timing min=%.3f median=%.3f max=%.3f\n", timings.front(),
              timings[timings.size() / 2], timings.back());

  VerificationReport report = verify_solution(
      problem, solver.x(), solver.y(), solver.z(), 1.0e-11);
  std::printf("independent verify valid=%d implied=%s message=%s\n", report.valid,
              status_name(report.implied_status), report.message.c_str());
  std::printf("verify metrics pres=%.3e dres=%.3e cx=%.3e cz=%.3e gap=%.3e\n",
              report.primal_eq_rel, report.dual_eq_rel,
              report.primal_cone_violation, report.dual_cone_violation,
              report.objective_gap_rel);
  return report.valid && last_status == Status::Optimal ? 0 : 1;
}
