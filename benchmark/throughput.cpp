#include "gsb/weighted_moments.hpp"

#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

namespace {

double seconds_since(const std::chrono::steady_clock::time_point& start) {
  return std::chrono::duration<double>(
             std::chrono::steady_clock::now() - start)
      .count();
}

std::uint64_t splitmix64(std::uint64_t& state) {
  state += 0x9e3779b97f4a7c15ULL;
  std::uint64_t z = state;
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

}  // namespace

int main(int argc, char** argv) {
  const std::size_t record_count =
      argc > 1 ? static_cast<std::size_t>(std::strtoull(argv[1], nullptr, 10))
               : 10'000'000ULL;
  const bool batch_mode = argc > 2 && std::string_view(argv[2]) == "batch";

  gsb::WeightedMoments moments;
  const auto start = std::chrono::steady_clock::now();

  if (!batch_mode) {
    std::uint64_t rng_state = 0x123456789abcdef0ULL;
    for (std::size_t i = 0; i < record_count; ++i) {
      const std::uint64_t random = splitmix64(rng_state);
      const double integer_part =
          static_cast<double>(static_cast<std::int64_t>(random % 2'000'001ULL) -
                              1'000'000LL);
      const double value = 1.0e9 + integer_part * 1.0e-6;
      const double weight =
          0.05 + static_cast<double>((random >> 20) % 10'000ULL) * 1.0e-4;
      moments.update(value, weight);
    }
  } else {
    constexpr std::size_t chunk_size = 65'536;
    std::vector<double> values(chunk_size);
    std::vector<double> weights(chunk_size);
    std::mt19937_64 rng(42);
    std::uniform_int_distribution<int> value_distribution(-1'000'000, 1'000'000);
    std::uniform_real_distribution<double> weight_distribution(0.05, 1.05);
    std::size_t processed = 0;
    while (processed < record_count) {
      const std::size_t current =
          std::min(chunk_size, record_count - processed);
      for (std::size_t i = 0; i < current; ++i) {
        values[i] = 1.0e9 + value_distribution(rng) * 1.0e-6;
        weights[i] = weight_distribution(rng);
      }
      moments.update_batch(values.data(), weights.data(), current);
      processed += current;
    }
  }

  const double elapsed = seconds_since(start);
  const auto snapshot = moments.snapshot();
  const double throughput = static_cast<double>(record_count) / elapsed;
  std::printf("mode=%s records=%zu state_bytes=%zu elapsed=%.4fs "
              "throughput=%.2f records/s\n",
              batch_mode ? "batch" : "single", record_count,
              sizeof(gsb::WeightedMoments), elapsed, throughput);
  std::printf("status=%d count=%llu weight=%.6g mean=%.12f variance=%.12f "
              "skew=%.12f excess=%.12f\n",
              static_cast<int>(snapshot.status),
              static_cast<unsigned long long>(snapshot.record_count),
              snapshot.total_weight, snapshot.mean, snapshot.variance,
              snapshot.skewness, snapshot.excess_kurtosis);
  return snapshot.ready() ? 0 : 2;
}
