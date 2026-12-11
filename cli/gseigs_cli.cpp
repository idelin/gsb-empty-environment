#include "gseigs/gseigs.hpp"

#include <algorithm>
#include <complex>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

bool read_matrix_market(const std::string& path, gseigs::SparseMatrix& matrix,
                        std::string& error) {
  std::ifstream input(path);
  if (!input) {
    error = "cannot open " + path;
    return false;
  }
  std::string line;
  if (!std::getline(input, line)) {
    error = "empty matrix file";
    return false;
  }
  std::istringstream header(line);
  std::string banner;
  std::string object;
  std::string storage;
  std::string field;
  std::string symmetry;
  header >> banner >> object >> storage >> field >> symmetry;
  if (banner != "%%MatrixMarket" || object != "matrix" ||
      storage != "coordinate") {
    error = "only Matrix Market coordinate matrices are supported";
    return false;
  }
  if (field != "real" && field != "integer" && field != "pattern") {
    error = "only real/integer/pattern Matrix Market matrices are supported";
    return false;
  }
  do {
    if (!std::getline(input, line)) {
      error = "missing size line";
      return false;
    }
  } while (!line.empty() && line[0] == '%');

  std::istringstream size_line(line);
  std::int64_t rows = 0;
  std::int64_t columns = 0;
  std::int64_t entries = 0;
  size_line >> rows >> columns >> entries;
  if (!size_line || rows <= 0 || columns <= 0 || entries < 0) {
    error = "invalid Matrix Market size line";
    return false;
  }
  std::vector<gseigs::Triplet> triplets;
  triplets.reserve(static_cast<std::size_t>(entries) * 2);
  for (std::int64_t i = 0; i < entries; ++i) {
    if (!std::getline(input, line)) {
      error = "truncated Matrix Market file";
      return false;
    }
    if (line.empty() || line[0] == '%') {
      --i;
      continue;
    }
    std::istringstream entry(line);
    std::int64_t row = 0;
    std::int64_t column = 0;
    double value = 1.0;
    entry >> row >> column;
    if (field != "pattern") {
      entry >> value;
    }
    if (!entry) {
      error = "invalid Matrix Market entry";
      return false;
    }
    triplets.push_back({row - 1, column - 1, value});
    if (symmetry == "symmetric" && row != column) {
      triplets.push_back({column - 1, row - 1, value});
    }
  }
  const gseigs::Status status =
      gseigs::make_sparse_matrix(rows, columns, std::move(triplets), matrix,
                                 &error);
  return status == gseigs::Status::ok;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::cerr << "usage: " << argv[0]
              << " A.mtx B.mtx [--nev K] [--shift RE IM] [--nearest]"
                 " [--tol TOL]\n";
    return 2;
  }
  gseigs::SparseMatrix A;
  gseigs::SparseMatrix B;
  std::string error;
  if (!read_matrix_market(argv[1], A, error) ||
      !read_matrix_market(argv[2], B, error)) {
    std::cerr << error << '\n';
    return 2;
  }

  gseigs::Options options;
  options.num_eigenvalues = 6;
  for (int i = 3; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--nev" && i + 1 < argc) {
      options.num_eigenvalues =
          static_cast<std::size_t>(std::max(0, std::atoi(argv[++i])));
    } else if (argument == "--shift" && i + 2 < argc) {
      options.shift = {std::atof(argv[++i]), std::atof(argv[++i])};
      options.target = gseigs::Target::nearest_shift;
    } else if (argument == "--nearest") {
      options.target = gseigs::Target::nearest_shift;
    } else if (argument == "--tol" && i + 1 < argc) {
      options.tolerance = std::atof(argv[++i]);
    } else {
      std::cerr << "unknown argument: " << argument << '\n';
      return 2;
    }
  }

  const gseigs::EigenResult result = gseigs::solve(A, B, options);
  std::cout.precision(17);
  std::cout << "status " << static_cast<int>(result.status) << " "
            << result.message << '\n';
  for (std::size_t i = 0; i < result.eigenvalues.size(); ++i) {
    std::cout << "eig " << i << " " << result.eigenvalues[i].real() << " "
              << result.eigenvalues[i].imag() << " residual "
              << (i < result.info.max_relative_residual
                      ? result.info.max_relative_residual
                      : 0.0)
              << '\n';
  }
  return result.ok() ? 0 : 1;
}
