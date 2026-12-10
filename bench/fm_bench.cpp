#include "fm_fused/fm_fused.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/resource.h>
#include <vector>

namespace {

struct BenchConfig {
  std::int64_t rows = 1'000'000;
  std::int64_t vocab = 1'000'000;
  int k_min = 128;
  int k_max = 256;
  std::vector<int> dimensions = {16, 32, 64, 128, 256};
  int repeats = 1;
  std::int64_t baseline_rows = 128;
  bool compare_baseline = true;
  bool validate = false;
  std::uint64_t seed = 0xf17e'dead'beef'cafeULL;
};

std::uint64_t SplitMix64(std::uint64_t& state) {
  state += 0x9e3779b97f4a7c15ULL;
  std::uint64_t z = state;
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

float RandomFloat(std::uint64_t& state, float scale) {
  const std::uint32_t bits =
      static_cast<std::uint32_t>(SplitMix64(state) >> 32);
  const float unit = static_cast<float>(bits) / 4294967296.0F;
  return (unit - 0.5F) * 2.0F * scale;
}

double NowSeconds() {
  using clock = std::chrono::steady_clock;
  return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

long CurrentMaxRssRaw() {
  struct rusage usage {};
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
    return usage.ru_maxrss;
  }
  return -1;
}

template <class T>
void NaivePairForwardBackward(
    const fm_fused::CsrInput<T, std::int32_t, std::int64_t>& csr,
    const fm_fused::EmbeddingTable<T>& table, const T* grad_output,
    T* output, T* grad_weights, T* grad_embeddings, double pair_scale) {
  const int dimension = table.dimension;
  const std::int64_t stride =
      table.stride == 0 ? static_cast<std::int64_t>(dimension)
                        : table.stride;
  const std::int64_t rows = csr.num_rows;

  for (std::int64_t row = 0; row < rows; ++row) {
    const std::int64_t begin = csr.row_ptr[row];
    const std::int64_t end = csr.row_ptr[row + 1];
    double row_output = 0.0;
    const double upstream = static_cast<double>(grad_output[row]);

    for (std::int64_t a = begin; a < end; ++a) {
      const std::int64_t id_a = csr.indices[a];
      const double weight_a = static_cast<double>(csr.weights[a]);
      const T* embedding_a = table.data + id_a * stride;

      for (std::int64_t b = a + 1; b < end; ++b) {
        const std::int64_t id_b = csr.indices[b];
        const double weight_b = static_cast<double>(csr.weights[b]);
        const T* embedding_b = table.data + id_b * stride;

        double dot = 0.0;
        for (int d = 0; d < dimension; ++d) {
          dot += static_cast<double>(embedding_a[d]) *
                 static_cast<double>(embedding_b[d]);
        }

        row_output += pair_scale * weight_a * weight_b * dot;
        grad_weights[a] = static_cast<T>(
            static_cast<double>(grad_weights[a]) +
            upstream * pair_scale * weight_b * dot);
        grad_weights[b] = static_cast<T>(
            static_cast<double>(grad_weights[b]) +
            upstream * pair_scale * weight_a * dot);

        const double embedding_factor =
            upstream * pair_scale * weight_a * weight_b;
        T* grad_a = grad_embeddings + id_a * stride;
        T* grad_b = grad_embeddings + id_b * stride;
        for (int d = 0; d < dimension; ++d) {
          grad_a[d] = static_cast<T>(
              static_cast<double>(grad_a[d]) +
              embedding_factor * static_cast<double>(embedding_b[d]));
          grad_b[d] = static_cast<T>(
              static_cast<double>(grad_b[d]) +
              embedding_factor * static_cast<double>(embedding_a[d]));
        }
      }
    }
    output[row] = static_cast<T>(row_output);
  }
}

void PrintUsage(const char* program) {
  std::printf(
      "Usage: %s [--rows N] [--vocab V] [--k-min K] [--k-max K] "
      "[--dims 16,32,64,128,256] [--repeats R] [--baseline-rows B] "
      "[--no-baseline] [--validated] [--seed S]\n",
      program);
}

bool ParseInt64(const char* text, std::int64_t& value) {
  char* end = nullptr;
  const long long parsed = std::strtoll(text, &end, 10);
  if (end == text || *end != '\0') return false;
  value = static_cast<std::int64_t>(parsed);
  return true;
}

bool ParseInt(const char* text, int& value) {
  std::int64_t parsed = 0;
  if (!ParseInt64(text, parsed)) return false;
  value = static_cast<int>(parsed);
  return value >= 1 && value <= 4096;
}

bool ParseConfig(int argc, char** argv, BenchConfig& config) {
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    auto next_value = [&](const char*& value) -> bool {
      if (i + 1 >= argc) return false;
      value = argv[++i];
      return true;
    };

    if (argument == "--help" || argument == "-h") {
      PrintUsage(argv[0]);
      return false;
    } else if (argument == "--rows") {
      const char* value = nullptr;
      if (!next_value(value) || !ParseInt64(value, config.rows) ||
          config.rows <= 0) {
        return false;
      }
    } else if (argument == "--vocab") {
      const char* value = nullptr;
      if (!next_value(value) || !ParseInt64(value, config.vocab) ||
          config.vocab <= 0) {
        return false;
      }
    } else if (argument == "--k-min") {
      const char* value = nullptr;
      if (!next_value(value) || !ParseInt(value, config.k_min)) return false;
    } else if (argument == "--k-max") {
      const char* value = nullptr;
      if (!next_value(value) || !ParseInt(value, config.k_max)) return false;
    } else if (argument == "--k") {
      const char* value = nullptr;
      int k = 0;
      if (!next_value(value) || !ParseInt(value, k)) return false;
      config.k_min = k;
      config.k_max = k;
    } else if (argument == "--dims") {
      const char* value = nullptr;
      if (!next_value(value)) return false;
      config.dimensions.clear();
      const std::string text = value;
      std::size_t start = 0;
      while (start < text.size()) {
        const std::size_t comma = text.find(',', start);
        const std::string token =
            text.substr(start, comma == std::string::npos ? std::string::npos
                                                            : comma - start);
        int dimension = 0;
        if (!ParseInt(token.c_str(), dimension)) return false;
        config.dimensions.push_back(dimension);
        if (comma == std::string::npos) break;
        start = comma + 1;
      }
    } else if (argument == "--repeats") {
      const char* value = nullptr;
      std::int64_t repeats = 0;
      if (!next_value(value) || !ParseInt64(value, repeats) || repeats < 1) {
        return false;
      }
      config.repeats = static_cast<int>(repeats);
    } else if (argument == "--baseline-rows") {
      const char* value = nullptr;
      if (!next_value(value) ||
          !ParseInt64(value, config.baseline_rows) ||
          config.baseline_rows <= 0) {
        return false;
      }
    } else if (argument == "--seed") {
      const char* value = nullptr;
      if (!next_value(value)) return false;
      config.seed = static_cast<std::uint64_t>(std::strtoull(value, nullptr, 10));
    } else if (argument == "--no-baseline") {
      config.compare_baseline = false;
    } else if (argument == "--validated") {
      config.validate = true;
    } else {
      std::fprintf(stderr, "Unknown argument: %s\n", argument.c_str());
      return false;
    }
  }
  return config.k_min >= 1 && config.k_max >= config.k_min &&
         !config.dimensions.empty();
}

template <class T>
double RunFused(const fm_fused::CsrInput<T, std::int32_t, std::int64_t>& csr,
                const fm_fused::EmbeddingTable<T>& table,
                const T* grad_output, T* output, T* grad_weights,
                T* grad_embeddings, const BenchConfig& config, int repeats) {
  fm_fused::RunOptions options;
  options.pair_scale = 1.0;
  options.validate = config.validate;
  options.check_finite = config.validate;

  auto call = [&]() {
    const fm_fused::Status status = fm_fused::ForwardBackward(
        csr, table, grad_output, output, grad_weights, grad_embeddings,
        options);
    if (status != fm_fused::Status::Ok) {
      std::fprintf(stderr, "Fused kernel failed: %s\n",
                   fm_fused::StatusName(status));
      std::exit(2);
    }
  };
  call();
  const double start = NowSeconds();
  for (int repeat = 0; repeat < repeats; ++repeat) call();
  return (NowSeconds() - start) / static_cast<double>(repeats);
}

}  // namespace

int main(int argc, char** argv) {
  BenchConfig config;
  if (!ParseConfig(argc, argv, config)) {
    PrintUsage(argv[0]);
    return 2;
  }

  std::uint64_t rng_state = config.seed;
  std::printf("FM fused benchmark\n");
  std::printf("rows=%lld vocab=%lld entries_per_row=[%d,%d] dims=",
              static_cast<long long>(config.rows),
              static_cast<long long>(config.vocab), config.k_min,
              config.k_max);
  for (int dimension : config.dimensions) std::printf("%d,", dimension);
  std::printf(" validate=%s repeats=%d baseline=%s\n",
              config.validate ? "on" : "off", config.repeats,
              config.compare_baseline ? "on" : "off");
  int maximum_dimension = 0;
  for (int dimension : config.dimensions) {
    maximum_dimension = std::max(maximum_dimension, dimension);
  }
  std::printf("library_scratch_bytes_per_call=%lld\n",
              static_cast<long long>(
                  fm_fused::RequiredScratchBytes(maximum_dimension)));
  std::printf("rss_raw_before=%.0f\n", static_cast<double>(CurrentMaxRssRaw()));

  std::vector<std::int64_t> row_ptr(
      static_cast<std::size_t>(config.rows) + 1);
  std::vector<std::int32_t> indices;
  std::vector<float> weights;
  const std::size_t reserve_entries =
      static_cast<std::size_t>(config.rows) *
      static_cast<std::size_t>(config.k_max);
  indices.reserve(reserve_entries);
  weights.reserve(reserve_entries);

  for (std::int64_t row = 0; row < config.rows; ++row) {
    row_ptr[static_cast<std::size_t>(row)] =
        static_cast<std::int64_t>(indices.size());
    const int count =
        config.k_min +
        static_cast<int>(SplitMix64(rng_state) %
                         static_cast<std::uint64_t>(config.k_max -
                                                     config.k_min + 1));
    for (int entry = 0; entry < count; ++entry) {
      const std::int64_t feature =
          static_cast<std::int64_t>(SplitMix64(rng_state) %
                                    static_cast<std::uint64_t>(config.vocab));
      indices.push_back(static_cast<std::int32_t>(feature));
      weights.push_back(RandomFloat(rng_state, 1.0F));
    }
  }
  row_ptr[static_cast<std::size_t>(config.rows)] =
      static_cast<std::int64_t>(indices.size());
  const std::int64_t nnz = row_ptr[static_cast<std::size_t>(config.rows)];
  std::vector<float> grad_output(
      static_cast<std::size_t>(config.rows), 1.0F);
  std::printf("generated nnz=%lld (%.2f entries/row)\n",
              static_cast<long long>(nnz),
              static_cast<double>(nnz) / static_cast<double>(config.rows));

  const std::int64_t baseline_rows =
      std::min(config.baseline_rows, config.rows);
  const std::int64_t baseline_nnz =
      row_ptr[static_cast<std::size_t>(baseline_rows)];
  double baseline_pair_count = 0.0;
  for (std::int64_t row = 0; row < baseline_rows; ++row) {
    const std::int64_t count =
        row_ptr[static_cast<std::size_t>(row + 1)] -
        row_ptr[static_cast<std::size_t>(row)];
    baseline_pair_count +=
        static_cast<double>(count) * static_cast<double>(count - 1) * 0.5;
  }
  const fm_fused::CsrInput<float, std::int32_t, std::int64_t> full_csr{
      config.rows, row_ptr.data(), indices.data(), weights.data()};
  const fm_fused::CsrInput<float, std::int32_t, std::int64_t> baseline_csr{
      baseline_rows, row_ptr.data(), indices.data(), weights.data()};

  for (int dimension : config.dimensions) {
    std::vector<float> embeddings(
        static_cast<std::size_t>(config.vocab) *
        static_cast<std::size_t>(dimension));
    for (float& value : embeddings) value = RandomFloat(rng_state, 0.1F);
    fm_fused::EmbeddingTable<float> table{
        config.vocab, dimension, 0, embeddings.data()};

    std::vector<float> grad_embeddings(embeddings.size(), 0.0F);
    std::vector<float> fused_output(
        static_cast<std::size_t>(config.rows), 0.0F);
    std::vector<float> fused_grad_weights(
        static_cast<std::size_t>(nnz), 0.0F);

    double baseline_seconds = 0.0;
    double fused_baseline_subset_seconds = 0.0;
    if (config.compare_baseline) {
      std::vector<float> baseline_output(
          static_cast<std::size_t>(baseline_rows), 0.0F);
      std::vector<float> baseline_grad_weights(
          static_cast<std::size_t>(baseline_nnz), 0.0F);
      std::vector<float> subset_output(
          static_cast<std::size_t>(baseline_rows), 0.0F);
      std::vector<float> subset_grad_weights(
          static_cast<std::size_t>(baseline_nnz), 0.0F);

      const double baseline_start = NowSeconds();
      NaivePairForwardBackward(baseline_csr, table, grad_output.data(),
                               baseline_output.data(),
                               baseline_grad_weights.data(),
                               grad_embeddings.data(), 1.0);
      baseline_seconds = NowSeconds() - baseline_start;

      std::fill(grad_embeddings.begin(), grad_embeddings.end(), 0.0F);
      fused_baseline_subset_seconds =
          RunFused(baseline_csr, table, grad_output.data(),
                   subset_output.data(), subset_grad_weights.data(),
                   grad_embeddings.data(), config, 1);

      const double speedup =
          baseline_seconds / fused_baseline_subset_seconds;
      std::printf(
          "D=%3d baseline_rows=%4lld baseline=%.6fs fused_subset=%.6fs "
          "speedup=%.2fx baseline_pairs~=%.3e\n",
          dimension, static_cast<long long>(baseline_rows),
          baseline_seconds, fused_baseline_subset_seconds, speedup,
          baseline_pair_count);
      std::fill(grad_embeddings.begin(), grad_embeddings.end(), 0.0F);
    }

    const double fused_seconds =
        RunFused(full_csr, table, grad_output.data(), fused_output.data(),
                 fused_grad_weights.data(), grad_embeddings.data(), config,
                 config.repeats);
    const double entries_per_second =
        static_cast<double>(nnz) / fused_seconds;
    const double element_dim_per_second =
        static_cast<double>(nnz) * static_cast<double>(dimension) /
        fused_seconds;
    std::printf(
        "D=%3d fused_full=%.6fs entries/s=%.3e element-D/s=%.3e "
        "output_check=%.6e rss_raw=%ld\n",
        dimension, fused_seconds, entries_per_second,
        element_dim_per_second,
        fused_output[0], CurrentMaxRssRaw());
  }

  std::printf("rss_raw_after=%ld (platform units; macOS bytes, Linux KiB)\n",
              CurrentMaxRssRaw());
  std::printf("Benchmark complete.\n");
  return 0;
}
