#include "gsb/tensor_stats/tensor_stats.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <time.h>
#include <sys/resource.h>
#include <vector>

using namespace gsb::tensor_stats;
using Matrix = std::vector<double>;

namespace {

std::uint64_t mix(std::uint64_t x) {
  x += 0x9e3779b97f4a7c15ULL;
  x ^= x >> 30;
  x *= 0xbf58476d1ce4e5b9ULL;
  x ^= x >> 27;
  x *= 0x94d049bb133111ebULL;
  x ^= x >> 31;
  return x;
}

double pseudo_normal(std::uint64_t seed) {
  const double u = static_cast<double>(mix(seed) >> 11) *
                   (1.0 / 9007199254740992.0);
  const double v = static_cast<double>(mix(seed + 0x1234567ULL) >> 11) *
                   (1.0 / 9007199254740992.0);
  return std::sqrt(-2.0 * std::log(std::max(u, 1.0e-15))) *
         std::cos(2.0 * 3.14159265358979323846 * v);
}

Matrix random_orthogonal(std::size_t n, std::uint64_t seed) {
  Matrix q(n * n, 0.0);
  for (std::size_t column = 0; column < n; ++column) {
    Matrix vector(n);
    for (std::size_t row = 0; row < n; ++row) {
      vector[row] = pseudo_normal(seed + column * 1009ULL + row * 9176ULL);
    }
    for (std::size_t previous = 0; previous < column; ++previous) {
      double dot = 0.0;
      for (std::size_t row = 0; row < n; ++row) {
        dot += vector[row] * q[row * n + previous];
      }
      for (std::size_t row = 0; row < n; ++row) {
        vector[row] -= dot * q[row * n + previous];
      }
    }
    double norm = 0.0;
    for (double value : vector) {
      norm += value * value;
    }
    norm = std::sqrt(norm);
    for (std::size_t row = 0; row < n; ++row) {
      q[row * n + column] = vector[row] / norm;
    }
  }
  return q;
}

Matrix make_pool_matrix(std::size_t n, std::size_t sample) {
  const Matrix q = random_orthogonal(n, 0xabcdef0123456789ULL + sample * 7919);
  Matrix eigenvalues(n);
  for (std::size_t k = 0; k < n; ++k) {
    const double fraction = static_cast<double>(k) /
                            static_cast<double>(std::max<std::size_t>(1, n - 1));
    const double logarithm = -11.512925464970229 + 23.025850929940457 * fraction;
    eigenvalues[k] = std::exp(logarithm);
  }
  Matrix result(n * n, 0.0);
  for (std::size_t k = 0; k < n; ++k) {
    for (std::size_t i = 0; i < n; ++i) {
      const double left = q[i * n + k] * eigenvalues[k];
      for (std::size_t j = 0; j < n; ++j) {
        result[i * n + j] += left * q[j * n + k];
      }
    }
  }
  return result;
}

double peak_rss_mib() {
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) != 0) {
    return 0.0;
  }
#if defined(__APPLE__)
  return static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
  return static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif
}

double thread_cpu_seconds() {
  timespec timestamp{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &timestamp);
  return static_cast<double>(timestamp.tv_sec) +
         static_cast<double>(timestamp.tv_nsec) * 1.0e-9;
}

}  // namespace

int main(int argc, char** argv) {
  std::size_t count = argc > 1 ? static_cast<std::size_t>(std::stoull(argv[1]))
                               : 1'000'000;
  std::size_t n = argc > 2 ? static_cast<std::size_t>(std::stoull(argv[2]))
                           : 16;
  constexpr std::size_t pool_size = 128;
  std::vector<Matrix> pool;
  pool.reserve(pool_size);
  for (std::size_t i = 0; i < pool_size; ++i) {
    pool.push_back(make_pool_matrix(n, i));
  }

  LogEuclideanStream stream(n);
  for (std::size_t i = 0; i < 1000; ++i) {
    const Status status = stream.add(pool[i % pool_size], 1.0);
    if (status != Status::Ok) {
      std::cerr << "warmup failed: " << status_message(status) << '\n';
      return 1;
    }
  }
  stream.reset(n);

  const auto start = std::chrono::steady_clock::now();
  const double cpu_start = thread_cpu_seconds();
  volatile double sink = 0.0;
  for (std::size_t i = 0; i < count; ++i) {
    const Matrix& matrix = pool[i % pool_size];
    const double weight = 0.75 + static_cast<double>(i % 17) * 0.0375;
    const Status status = stream.add(matrix, weight);
    if (status != Status::Ok) {
      std::cerr << "benchmark add failed: " << status_message(status) << '\n';
      return 1;
    }
  }
  const auto end = std::chrono::steady_clock::now();
  const double cpu_end = thread_cpu_seconds();
  const double elapsed_seconds =
      std::chrono::duration<double>(end - start).count();
  const double cpu_seconds = cpu_end - cpu_start;

  StatisticsResult result;
  const Status status = stream.compute(result);
  if (status != Status::Ok) {
    std::cerr << "finalize failed: " << status_message(status) << '\n';
    return 1;
  }
  sink = result.mean[0] + result.dispersion;

  const double throughput = static_cast<double>(count) / elapsed_seconds;
  const double cpu_throughput =
      cpu_seconds > 0.0 ? static_cast<double>(count) / cpu_seconds : 0.0;
  std::cout << std::fixed << std::setprecision(3);
  std::cout << "dimension=" << n << " samples=" << count
            << " elapsed_s=" << elapsed_seconds
            << " throughput_per_s=" << throughput << '\n';
  std::cout << "thread_cpu_s=" << cpu_seconds
            << " cpu_throughput_per_s=" << cpu_throughput << '\n';
  std::cout << "accumulator_bytes=" << stream.resident_bytes()
            << " peak_rss_mib=" << peak_rss_mib()
            << " dispersion=" << static_cast<double>(result.dispersion)
            << " checksum=" << sink << '\n';
  return throughput >= 150'000.0 ? 0 : 2;
}
