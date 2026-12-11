#include "gseigs/gseigs.hpp"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>

int main(int argc, char** argv) {
  const std::int64_t n = argc > 1 ? std::atoll(argv[1]) : 100000;
  const std::size_t nev =
      argc > 2 ? static_cast<std::size_t>(std::atoll(argv[2])) : 64;
  std::vector<gseigs::Triplet> a_entries;
  std::vector<gseigs::Triplet> b_entries;
  a_entries.reserve(static_cast<std::size_t>(5 * n));
  b_entries.reserve(static_cast<std::size_t>(n));
  for (std::int64_t i = 0; i < n; ++i) {
    a_entries.push_back({i, i, 2.0 + 0.01 * static_cast<double>(i % 17)});
    b_entries.push_back({i, i, 1.0});
    if (i + 1 < n) {
      const double value = -1.0 - 0.0001 * static_cast<double>(i % 7);
      a_entries.push_back({i, i + 1, value});
      a_entries.push_back({i + 1, i, value});
    }
    if (i + 4 < n) {
      const double value = 0.001;
      a_entries.push_back({i, i + 4, value});
      a_entries.push_back({i + 4, i, value});
    }
  }
  gseigs::SparseMatrix A;
  gseigs::SparseMatrix B;
  gseigs::make_sparse_matrix(n, n, std::move(a_entries), A);
  gseigs::make_sparse_matrix(n, n, std::move(b_entries), B);

  gseigs::Options options;
  options.num_eigenvalues = nev;
  options.tolerance = 1.0e-11;
  if (argc > 3) {
    options.basis_size = static_cast<std::size_t>(std::atoll(argv[3]));
  }
  if (argc > 4) {
    options.max_restarts = static_cast<std::size_t>(std::atoll(argv[4]));
  }
  options.target = gseigs::Target::largest_magnitude;
  const auto begin = std::chrono::steady_clock::now();
  const gseigs::EigenResult result = gseigs::solve(A, B, options);
  const auto end = std::chrono::steady_clock::now();
  std::cout << "order " << n << " nnz " << A.nnz() << " status "
            << static_cast<int>(result.status) << " " << result.message
            << "\nrestarts " << result.info.restarts << " solves "
            << result.info.linear_solves << " maxr "
            << result.info.max_relative_residual << " maxl "
            << result.info.max_relative_left_residual << "\nseconds "
            << std::chrono::duration<double>(end - begin).count() << '\n';
  return result.ok() ? 0 : 1;
}
