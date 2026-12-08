#include "batch_lu/batch_lu.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

int main() {
  const int n = 64;
  std::vector<double> a(static_cast<std::size_t>(n) * n);
  std::vector<double> x(n);
  unsigned long long state = 0x314159ULL;
  for (int i = 0; i < n; ++i) {
    for (int j = 0; j < n; ++j) {
      state = state * 6364136223846793005ULL + 1442695040888963407ULL;
      double r = 2.0 *
                 (static_cast<double>((state >> 11) & ((1ULL << 53) - 1)) /
                  static_cast<double>(1ULL << 53)) - 1.0;
      double value = r;
      if (i == j) value += 5.0 + r;
      value /= static_cast<double>(n);
      if (i == j) value += 1.0;
      a[static_cast<std::size_t>(i) * n + j] = value;
    }
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    x[i] = 2.0 *
               (static_cast<double>((state >> 11) & ((1ULL << 53) - 1)) /
                static_cast<double>(1ULL << 53)) -
           1.0;
  }
  std::vector<double> b(n, 0.0);
  for (int i = 0; i < n; ++i) {
    for (int j = 0; j < n; ++j) {
      b[i] += a[static_cast<std::size_t>(i) * n + j] * x[j];
    }
  }
  std::vector<double> y(n, 0.0);
  batch_lu::Equation eq{{a.data(), n, n, n}, b.data(), y.data(), 1, 1};
  batch_lu::Workspace ws(n);
  batch_lu::Status st;
  double err = 0.0;
  batch_lu::solve_batch(ws, &eq, 1, &st, &err);
  std::printf("status=%s err=%.17g\n", batch_lu::status_name(st), err);
  double max_diff = 0.0;
  for (int i = 0; i < n; ++i) {
    max_diff = std::max(max_diff, std::abs(y[i] - x[i]));
  }
  std::printf("max_diff=%.17g bwe=%.17g\n", max_diff,
              batch_lu::componentwise_backward_error(eq.a, b.data(), y.data()));
}
