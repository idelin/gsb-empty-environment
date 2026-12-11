#include "lattice/lattice.hpp"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#if defined(__unix__) || defined(__APPLE__)
#include <sys/resource.h>
#endif
#include <vector>

namespace {

using lattice::BigInt;
using lattice::Matrix;
using lattice::Vector;

BigInt random_big(std::mt19937_64& rng, unsigned limbs) {
  BigInt value = 0;
  for (unsigned i = 0; i < limbs; ++i) {
    value <<= 32;
    value += BigInt(static_cast<unsigned long long>(rng()));
  }
  if (rng() & 1) value.negate();
  return value;
}

Matrix make_problem(std::size_t n, unsigned limbs) {
  std::mt19937_64 rng(987654321);
  Matrix basis(n, Vector(n));
  for (auto& row : basis) {
    for (auto& value : row) value = random_big(rng, limbs);
  }
  for (std::size_t i = 0; i < n; ++i) {
    basis[i][i] = random_big(rng, limbs);
    basis[i][i].set_negative(false);
    basis[i][i] += BigInt(1) << (limbs * 32 - 2);
  }
  return basis;
}

}  // namespace

int main(int argc, char** argv) {
  std::size_t n = 128;
  unsigned limbs = 8;
  bool certify = false;
  if (argc > 1) n = static_cast<std::size_t>(std::stoul(argv[1]));
  if (argc > 2) limbs = static_cast<unsigned>(std::stoul(argv[2]));
  if (argc > 3) certify = std::string(argv[3]) == "certify";
  const Matrix basis = make_problem(n, limbs);
  const auto start = std::chrono::steady_clock::now();
  auto result = lattice::lll_reduce(basis, 0.99L);
  const auto stop = std::chrono::steady_clock::now();
  if (!result.success) {
    std::cerr << "reduction failed: " << result.error.message << "\n";
    return 1;
  }
  const double seconds =
      std::chrono::duration<double>(stop - start).count();
  std::cout << "dimension=" << n << " limbs=" << limbs
            << " seconds=" << seconds
            << " size_reductions=" << result.size_reduction_steps
            << " swaps=" << result.swap_steps << "\n";
#if defined(__unix__) || defined(__APPLE__)
  struct rusage usage {};
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
    std::uint64_t bytes = static_cast<std::uint64_t>(usage.ru_maxrss);
#ifndef __APPLE__
    bytes *= 1024;
#endif
    std::cout << "max_rss_bytes=" << bytes << "\n";
  }
#endif
  if (certify) {
    const auto cert_start = std::chrono::steady_clock::now();
    const auto certificate =
        lattice::certify_lll(basis, result.basis, result.transform, 0.99L);
    const auto cert_stop = std::chrono::steady_clock::now();
    std::cout << "certificate=" << (certificate.valid ? "ok" : "failed")
              << " certificate_seconds="
              << std::chrono::duration<double>(cert_stop - cert_start).count()
              << "\n";
  }
  return 0;
}
