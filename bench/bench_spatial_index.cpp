#include "spatial_index/spatial_index.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <random>
#include <string>
#include <vector>

using namespace spatial_index;
using Clock = std::chrono::steady_clock;

namespace {

double elapsed_ms(Clock::time_point start, Clock::time_point end) {
  return std::chrono::duration<double, std::milli>(end - start).count();
}

double thread_cpu_ms() {
  timespec now{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
  return static_cast<double>(now.tv_sec) * 1000.0 +
         static_cast<double>(now.tv_nsec) / 1.0e6;
}

std::vector<float> make_strip_cloud(std::size_t count, int dimension, std::uint64_t seed) {
  std::mt19937_64 rng(seed);
  std::normal_distribution<float> normal(0.0f, 1.0f);
  std::uniform_real_distribution<float> uniform(-1.0f, 1.0f);
  constexpr int strip_count = 128;
  std::vector<std::vector<float>> center(strip_count, std::vector<float>(dimension));
  std::vector<std::vector<float>> direction(strip_count, std::vector<float>(dimension));
  std::vector<float> length(strip_count);
  std::vector<float> noise(strip_count);
  for (int strip = 0; strip < strip_count; ++strip) {
    float norm = 0.0f;
    for (int j = 0; j < dimension; ++j) {
      center[strip][j] = normal(rng) * 10.0f;
      direction[strip][j] = normal(rng);
      norm += direction[strip][j] * direction[strip][j];
    }
    const float inverse_norm = 1.0f / std::sqrt(norm);
    for (float& value : direction[strip]) value *= inverse_norm;
    length[strip] = 20.0f + 30.0f * std::fabs(normal(rng));
    noise[strip] = 0.005f + 0.020f * std::uniform_real_distribution<float>(0.0f, 1.0f)(rng);
  }

  std::vector<float> cloud(count * static_cast<std::size_t>(dimension));
  for (std::size_t i = 0; i < count; ++i) {
    const int strip = static_cast<int>(rng() % strip_count);
    const float along = uniform(rng) * length[strip];
    for (int j = 0; j < dimension; ++j) {
      cloud[i * dimension + j] =
          center[strip][j] + direction[strip][j] * along + normal(rng) * noise[strip];
    }
  }
  return cloud;
}

std::vector<float> make_strip_queries(std::size_t count, int dimension, std::uint64_t seed) {
  std::mt19937_64 rng(seed);
  std::normal_distribution<float> normal(0.0f, 1.0f);
  std::uniform_real_distribution<float> uniform(-1.0f, 1.0f);
  constexpr int strip_count = 128;
  std::vector<std::vector<float>> center(strip_count, std::vector<float>(dimension));
  std::vector<std::vector<float>> direction(strip_count, std::vector<float>(dimension));
  std::vector<float> length(strip_count);
  std::vector<float> noise(strip_count);
  for (int strip = 0; strip < strip_count; ++strip) {
    float norm = 0.0f;
    for (int j = 0; j < dimension; ++j) {
      center[strip][j] = normal(rng) * 10.0f;
      direction[strip][j] = normal(rng);
      norm += direction[strip][j] * direction[strip][j];
    }
    const float inverse_norm = 1.0f / std::sqrt(norm);
    for (float& value : direction[strip]) value *= inverse_norm;
    length[strip] = 20.0f + 30.0f * std::fabs(normal(rng));
    noise[strip] = 0.005f + 0.020f * std::uniform_real_distribution<float>(0.0f, 1.0f)(rng);
  }

  std::vector<float> queries(count * static_cast<std::size_t>(dimension));
  for (std::size_t i = 0; i < count; ++i) {
    const int strip = static_cast<int>(rng() % strip_count);
    const float along = uniform(rng) * length[strip];
    for (int j = 0; j < dimension; ++j) {
      queries[i * dimension + j] =
          center[strip][j] + direction[strip][j] * along +
          normal(rng) * noise[strip] + normal(rng) * 0.001f;
    }
  }
  return queries;
}

struct Args {
  std::size_t n = 1'500'000;
  std::size_t q = 100'000;
  int dimension = 16;
  int k = 16;
  int leaf = 32;
  int fanout = 4;
  std::uint64_t seed = 20261210ULL;
  std::size_t verify_queries = 64;
  std::size_t brute_queries = 128;
  std::size_t radius_queries = 10'000;
  float radius = 0.35f;
  bool check_target = false;
};

std::string get_arg(int argc, char** argv, const std::string& name, const std::string& fallback) {
  for (int i = 1; i + 1 < argc; ++i) {
    if (name == argv[i]) return argv[i + 1];
  }
  return fallback;
}

Args parse_args(int argc, char** argv) {
  Args args;
  args.n = static_cast<std::size_t>(std::strtoull(get_arg(argc, argv, "--n", "1500000").c_str(), nullptr, 10));
  args.q = static_cast<std::size_t>(std::strtoull(get_arg(argc, argv, "--q", "100000").c_str(), nullptr, 10));
  args.dimension = std::atoi(get_arg(argc, argv, "--dim", "16").c_str());
  args.k = std::atoi(get_arg(argc, argv, "--k", "16").c_str());
  args.leaf = std::atoi(get_arg(argc, argv, "--leaf", "32").c_str());
  args.fanout = std::atoi(get_arg(argc, argv, "--fanout", "4").c_str());
  args.verify_queries = static_cast<std::size_t>(std::strtoull(get_arg(argc, argv, "--verify", "64").c_str(), nullptr, 10));
  args.brute_queries = static_cast<std::size_t>(std::strtoull(get_arg(argc, argv, "--brute-q", "128").c_str(), nullptr, 10));
  args.radius_queries = static_cast<std::size_t>(std::strtoull(get_arg(argc, argv, "--radius-q", "10000").c_str(), nullptr, 10));
  args.radius = static_cast<float>(std::atof(get_arg(argc, argv, "--radius", "0.35").c_str()));
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--check-target") args.check_target = true;
  }
  return args;
}

struct BruteCandidate {
  float score;
  std::uint32_t id;
};

bool brute_key_less(const BruteCandidate& a, const BruteCandidate& b) {
  if (a.score != b.score) return a.score < b.score;
  return a.id < b.id;
}

void naive_knn_one(const float* cloud, int dimension, std::uint32_t count,
                   const float* query, int k, std::vector<BruteCandidate>& best) {
  best.clear();
  best.reserve(static_cast<std::size_t>(k));
  for (std::uint32_t id = 0; id < count; ++id) {
    const float* point = cloud + static_cast<std::size_t>(id) * dimension;
    float score = 0.0f;
    for (int j = 0; j < dimension; ++j) {
      const float delta = point[j] - query[j];
      score += delta * delta;
    }
    const BruteCandidate candidate{score, id};
    if (static_cast<int>(best.size()) < k) {
      auto position = std::lower_bound(best.begin(), best.end(), candidate, brute_key_less);
      best.insert(position, candidate);
    } else if (brute_key_less(candidate, best.back())) {
      auto position = std::lower_bound(best.begin(), best.end(), candidate, brute_key_less);
      best.insert(position, candidate);
      best.pop_back();
    }
  }
}

std::vector<KnnResult> reference_knn_double(const float* cloud, int dimension,
                                          std::uint32_t count, const float* query, int k) {
  std::vector<std::pair<double, std::uint32_t>> candidates;
  candidates.reserve(count);
  for (std::uint32_t id = 0; id < count; ++id) {
    const float* point = cloud + static_cast<std::size_t>(id) * dimension;
    double score = 0.0;
    for (int j = 0; j < dimension; ++j) {
      const double delta = static_cast<double>(point[j]) - static_cast<double>(query[j]);
      score += delta * delta;
    }
    candidates.emplace_back(score, id);
  }
  std::sort(candidates.begin(), candidates.end(),
           [](const auto& a, const auto& b) {
             if (a.first != b.first) return a.first < b.first;
             return a.second < b.second;
           });
  std::vector<KnnResult> result;
  result.resize(k);
  for (int i = 0; i < k; ++i) result[i] = {candidates[i].second, std::sqrt(candidates[i].first)};
  return result;
}

}  // namespace

int main(int argc, char** argv) {
  const Args args = parse_args(argc, argv);
  const std::size_t raw_bytes = args.n * static_cast<std::size_t>(args.dimension) * sizeof(float);
  bool success = true;

  auto generation_start = Clock::now();
  std::vector<float> cloud = make_strip_cloud(args.n, args.dimension, args.seed);
  std::vector<float> queries = make_strip_queries(args.q, args.dimension, args.seed);
  const double generation_ms = elapsed_ms(generation_start, Clock::now());
  std::printf("BENCH generate n=%zu q=%zu dim=%d ms=%.2f\n", args.n, args.q,
              args.dimension, generation_ms);

  SpatialIndex index;
  BuildOptions options;
  options.leaf_capacity = args.leaf;
  options.fanout = args.fanout;
  auto build_wall_start = Clock::now();
  const double build_cpu_start = thread_cpu_ms();
  Status build_status = index.build({args.dimension, args.n, cloud.data()}, options);
  const double build_cpu_ms = thread_cpu_ms() - build_cpu_start;
  const double build_ms = elapsed_ms(build_wall_start, Clock::now());
  if (build_status != Status::Ok) {
    std::printf("BENCH build failed status=%d (%s)\n", static_cast<int>(build_status),
                status_text(build_status));
    return 2;
  }
  const std::size_t index_bytes = index.memoryBytes();
  const double memory_ratio = static_cast<double>(index_bytes) / static_cast<double>(raw_bytes);
  std::printf("BENCH build ms=%.2f cpu_ms=%.2f index_bytes=%zu raw_bytes=%zu memory_ratio=%.3f\n",
              build_ms, build_cpu_ms, index_bytes, raw_bytes, memory_ratio);

  QueryWorkspace workspace = index.createWorkspace();
  std::vector<KnnResult> knn(static_cast<std::size_t>(args.q) * args.k);
  std::fill(knn.begin(), knn.end(), KnnResult{});

  const double knn_cpu_start = thread_cpu_ms();
  auto knn_start = Clock::now();
  Status knn_status = index.batchKnn(queries.data(), args.q, args.k, knn.data(), workspace);
  const double knn_ms = elapsed_ms(knn_start, Clock::now());
  const double knn_cpu_ms = thread_cpu_ms() - knn_cpu_start;
  if (knn_status != Status::Ok) {
    std::printf("BENCH knn failed status=%d (%s)\n", static_cast<int>(knn_status),
                status_text(knn_status));
    return 2;
  }
  std::printf("BENCH knn q=%zu k=%d ms=%.3f cpu_ms=%.3f qps=%.0f us_per_query=%.3f target_180ms=%s\n",
              args.q, args.k, knn_ms, knn_cpu_ms, args.q / (knn_ms / 1000.0),
              knn_ms * 1000.0 / static_cast<double>(args.q),
              knn_ms <= 180.0 ? "PASS" : "FAIL");
  if (args.check_target && knn_ms > 180.0) success = false;
  if (memory_ratio > 1.9) {
    std::printf("BENCH memory target FAIL ratio=%.3f\n", memory_ratio);
    success = false;
  }

  std::size_t verified = 0;
  bool verification_passed = true;
  const std::size_t verify_count = std::min(args.verify_queries, args.q);
  for (std::size_t q = 0; q < verify_count; ++q) {
    const float* query = queries.data() + q * args.dimension;
    std::vector<KnnResult> expected = reference_knn_double(cloud.data(), args.dimension,
                                                           static_cast<std::uint32_t>(args.n),
                                                           query, args.k);
    const KnnResult* actual = knn.data() + q * args.k;
    for (int k = 0; k < args.k; ++k) {
      if (actual[k].id != expected[k].id) {
        std::printf("BENCH verify MISMATCH q=%zu k=%d actual_id=%u expected_id=%u\n",
                    q, k, actual[k].id, expected[k].id);
        verification_passed = false;
        success = false;
        break;
      }
      const double tolerance = 1.0e-5 * std::max(1.0, expected[k].distance);
      if (std::fabs(actual[k].distance - expected[k].distance) > tolerance) {
        std::printf("BENCH verify DISTANCE MISMATCH q=%zu k=%d actual=%.12g expected=%.12g\n",
                    q, k, actual[k].distance, expected[k].distance);
        verification_passed = false;
        success = false;
        break;
      }
    }
    ++verified;
  }
  std::printf("BENCH verify knn queries=%zu %s\n", verified,
              verification_passed ? "PASS" : "FAIL");
  if (!verification_passed) success = false;

  std::vector<BruteCandidate> brute_best;
  const std::size_t brute_count = std::min(args.brute_queries, args.q);
  auto brute_start = Clock::now();
  for (std::size_t q = 0; q < brute_count; ++q) {
    naive_knn_one(cloud.data(), args.dimension, static_cast<std::uint32_t>(args.n),
                  queries.data() + q * args.dimension, args.k, brute_best);
  }
  const double brute_ms = elapsed_ms(brute_start, Clock::now());
  const double brute_per_query_ms = brute_ms / static_cast<double>(brute_count);
  const double estimated_brute_100k_ms = brute_per_query_ms * 100'000.0;
  const double speedup_vs_naive = estimated_brute_100k_ms / knn_ms;
  std::printf("BENCH naive subset q=%zu ms=%.3f per_query_ms=%.4f estimated_100k_ms=%.1f speedup_vs_index=%.1fx target_30x=%s\n",
              brute_count, brute_ms, brute_per_query_ms, estimated_brute_100k_ms,
              speedup_vs_naive, speedup_vs_naive >= 30.0 ? "PASS" : "FAIL");
  if (args.check_target && speedup_vs_naive < 30.0) success = false;

  if (args.radius_queries > 0 && args.radius_queries <= args.q) {
    const std::size_t rq = args.radius_queries;
    std::vector<float> radii(rq, args.radius);
    std::vector<std::uint32_t> counts(rq, 0);
    QueryWorkspace radius_workspace = index.createWorkspace();
    auto radius_count_start = Clock::now();
    Status radius_status = index.batchRadiusCounts(
        queries.data(), rq, radii.data(), counts.data(), radius_workspace);
    const double radius_count_ms = elapsed_ms(radius_count_start, Clock::now());
    if (radius_status != Status::Ok) {
      std::printf("BENCH radius counts failed status=%d\n", static_cast<int>(radius_status));
      success = false;
    } else {
      std::uint64_t total_hits = 0;
      std::vector<std::uint32_t> offsets(rq + 1, 0);
      for (std::size_t q = 0; q < rq; ++q) {
        total_hits += counts[q];
        offsets[q + 1] = static_cast<std::uint32_t>(total_hits);
      }
      std::vector<RadiusResult> radius_hits(static_cast<std::size_t>(total_hits));
      RadiusBuffer buffer{offsets.data(), radius_hits.data(), radius_hits.size()};
      auto radius_fill_start = Clock::now();
      Status fill_status = index.batchRadiusFill(queries.data(), rq, radii.data(), buffer,
                                                 radius_workspace);
      const double radius_fill_ms = elapsed_ms(radius_fill_start, Clock::now());
      std::printf("BENCH radius q=%zu radius=%.3f hits=%llu count_ms=%.3f fill_ms=%.3f status=%d\n",
                  rq, args.radius, static_cast<unsigned long long>(total_hits),
                  radius_count_ms, radius_fill_ms, static_cast<int>(fill_status));
      if (fill_status != Status::Ok) success = false;
    }
  }

  std::printf("BENCH RESULT %s\n", success ? "PASS" : "FAIL");
  return success ? 0 : 1;
}
