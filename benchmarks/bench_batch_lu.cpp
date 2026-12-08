#include "batch_lu/batch_lu.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <limits>
#include <vector>

namespace {

class Random {
 public:
  explicit Random(unsigned long long seed) : state_(seed) {}

  double symmetric() {
    state_ = state_ * 6364136223846793005ULL + 1442695040888963407ULL;
    return 2.0 *
               (static_cast<double>((state_ >> 11) & ((1ULL << 53) - 1)) /
                static_cast<double>(1ULL << 53)) -
           1.0;
  }

 private:
  unsigned long long state_;
};

void matvec(int n, const double* a, const double* x, double* b) {
  for (int row = 0; row < n; ++row) {
    double sum = 0.0;
    for (int column = 0; column < n; ++column) {
      sum += a[static_cast<std::size_t>(row) * n + column] * x[column];
    }
    b[row] = sum;
  }
}

// Deliberately scalar, cache-unfriendly, triple-nested reference. It uses the
// same partial-pivoting scheme as the optimized solver, so the comparison is
// algorithmic/cache optimization rather than a weaker numerical method.
void reference_solve(const double* input, int n, const double* rhs,
                     double* solution, double* work) {
  std::copy(input, input + static_cast<std::size_t>(n) * n, work);
  for (int row = 0; row < n; ++row) {
    solution[row] = rhs[row];
  }

  for (int column = 0; column < n; ++column) {
    int pivot_row = column;
    double pivot = std::abs(work[static_cast<std::size_t>(column) * n + column]);
    for (int row = column + 1; row < n; ++row) {
      const double candidate =
          std::abs(work[static_cast<std::size_t>(row) * n + column]);
      if (candidate > pivot) {
        pivot = candidate;
        pivot_row = row;
      }
    }
    if (pivot_row != column) {
      for (int index = 0; index < n; ++index) {
        std::swap(work[static_cast<std::size_t>(column) * n + index],
                  work[static_cast<std::size_t>(pivot_row) * n + index]);
      }
      std::swap(solution[column], solution[pivot_row]);
    }

    const double inverse =
        1.0 / work[static_cast<std::size_t>(column) * n + column];
    for (int row = column + 1; row < n; ++row) {
      const double factor =
          work[static_cast<std::size_t>(row) * n + column] * inverse;
      work[static_cast<std::size_t>(row) * n + column] = factor;
      for (int trailing = column + 1; trailing < n; ++trailing) {
        work[static_cast<std::size_t>(row) * n + trailing] -=
            factor * work[static_cast<std::size_t>(column) * n + trailing];
      }
    }
  }

  for (int row = 0; row < n; ++row) {
    for (int column = 0; column < row; ++column) {
      solution[row] -=
          work[static_cast<std::size_t>(row) * n + column] * solution[column];
    }
  }
  for (int row = n - 1; row >= 0; --row) {
    for (int column = row + 1; column < n; ++column) {
      solution[row] -=
          work[static_cast<std::size_t>(row) * n + column] * solution[column];
    }
    solution[row] /= work[static_cast<std::size_t>(row) * n + row];
  }
}

struct Data {
  int n = 0;
  int count = 0;
  std::vector<double> a;
  std::vector<double> x;
  std::vector<double> b;
};

Data make_data(int n, int count) {
  Data data;
  data.n = n;
  data.count = count;
  data.a.resize(static_cast<std::size_t>(count) * n * n);
  data.x.resize(static_cast<std::size_t>(count) * n);
  data.b.resize(static_cast<std::size_t>(count) * n);
  Random random(0x12345678ULL + static_cast<unsigned long long>(n));

  for (int item = 0; item < count; ++item) {
    const std::size_t matrix_offset = static_cast<std::size_t>(item) * n * n;
    const std::size_t rhs_offset = static_cast<std::size_t>(item) * n;
    for (int row = 0; row < n; ++row) {
      double row_scale = 1.0;
      if (item % 4 == 0) {
        row_scale = std::pow(
            10.0, 12.0 - 24.0 * static_cast<double>((row * 19 + item) % 25) / 24.0);
      }
      for (int column = 0; column < n; ++column) {
        double value = random.symmetric() * 0.05;
        if (row == column) {
          value += 1.0;
        }
        data.a[matrix_offset + static_cast<std::size_t>(row) * n + column] =
            value * row_scale;
      }
      data.x[rhs_offset + row] = random.symmetric();
    }
    matvec(n, data.a.data() + matrix_offset, data.x.data() + rhs_offset,
           data.b.data() + rhs_offset);
  }
  return data;
}

template <typename Callable>
double elapsed_ms(Callable&& callable) {
  const auto start = std::chrono::steady_clock::now();
  callable();
  const auto stop = std::chrono::steady_clock::now();
  return std::chrono::duration<double, std::milli>(stop - start).count();
}

bool run_case(int n, int count, int repeats) {
  Data data = make_data(n, count);
  std::vector<double> reference_solution(static_cast<std::size_t>(count) * n);
  std::vector<double> reference_work(static_cast<std::size_t>(n) * n);
  std::vector<double> optimized_solution(static_cast<std::size_t>(count) * n);
  batch_lu::Workspace workspace(n);
  std::vector<batch_lu::Status> statuses(static_cast<std::size_t>(count));
  std::vector<double> errors(static_cast<std::size_t>(count));
  std::vector<batch_lu::Equation> equations(static_cast<std::size_t>(count));
  for (int item = 0; item < count; ++item) {
    const std::size_t matrix_offset = static_cast<std::size_t>(item) * n * n;
    const std::size_t rhs_offset = static_cast<std::size_t>(item) * n;
    equations[static_cast<std::size_t>(item)] = {
        {data.a.data() + matrix_offset, n, n, n},
        data.b.data() + rhs_offset,
        optimized_solution.data() + rhs_offset,
        1,
        1,
    };
  }

  auto optimized = [&]() {
    batch_lu::solve_batch(workspace, equations.data(), equations.size(),
                          statuses.data(), errors.data());
  };

  double reference_time = std::numeric_limits<double>::infinity();
  for (int repeat = 0; repeat < repeats; ++repeat) {
    const double current = elapsed_ms([&]() {
      for (int item = 0; item < count; ++item) {
        const std::size_t matrix_offset = static_cast<std::size_t>(item) * n * n;
        const std::size_t rhs_offset = static_cast<std::size_t>(item) * n;
        reference_solve(data.a.data() + matrix_offset, n,
                        data.b.data() + rhs_offset,
                        reference_solution.data() + rhs_offset,
                        reference_work.data());
      }
    });
    reference_time = std::min(reference_time, current);
  }

  double optimized_time = std::numeric_limits<double>::infinity();
  optimized();
  for (int repeat = 0; repeat < repeats; ++repeat) {
    const double current = elapsed_ms(optimized);
    optimized_time = std::min(optimized_time, current);
  }

  double maximum_error = 0.0;
  bool all_ok = true;
  for (int item = 0; item < count; ++item) {
    all_ok = all_ok && statuses[static_cast<std::size_t>(item)] ==
                           batch_lu::Status::ok;
    maximum_error =
        std::max(maximum_error, errors[static_cast<std::size_t>(item)]);
  }

  const double speedup = reference_time / optimized_time;
  std::cout << "n=" << n << " count=" << count
            << " reference=" << reference_time << " ms"
            << " optimized=" << optimized_time << " ms"
            << " speedup=" << speedup << "x"
            << " max_backward_error=" << maximum_error << '\n';

  return all_ok && maximum_error <= 1e-13 && speedup >= 25.0;
}

}  // namespace

int main() {
  bool passed = true;
  passed = run_case(16, 256, 3) && passed;
  passed = run_case(64, 96, 3) && passed;
  passed = run_case(128, 32, 3) && passed;
  passed = run_case(256, 12, 2) && passed;

  if (!passed) {
    std::cerr << "benchmark requirement not met\n";
    return 1;
  }
  return 0;
}
