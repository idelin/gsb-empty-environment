#include "tail_risk/tail_risk.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

using namespace tail_risk;

namespace {

double arg_value(int argc, char** argv, const char* name, double fallback) {
    const std::string target = std::string("--") + name + "=";
    for (int i = 1; i < argc; ++i) {
        std::string argument = argv[i];
        if (argument.rfind(target, 0) == 0) {
            return std::stod(argument.substr(target.size()));
        }
    }
    return fallback;
}

std::size_t arg_size(int argc, char** argv, const char* name,
                     std::size_t fallback) {
    return static_cast<std::size_t>(arg_value(argc, argv, name,
                                              static_cast<double>(fallback)));
}

bool arg_flag(int argc, char** argv, const char* name) {
    const std::string target = std::string("--") + name;
    for (int i = 1; i < argc; ++i) {
        if (target == argv[i]) return true;
    }
    return false;
}

double now_seconds() {
    return std::chrono::duration<double>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

int main(int argc, char** argv) {
    const std::size_t n = arg_size(argc, argv, "n", 10'000'000);
    const std::size_t capacity = arg_size(argc, argv, "cap", kDefaultCapacity);
    const std::size_t staging =
        arg_size(argc, argv, "staging", kDefaultStagingCapacity);
    const std::uint64_t seed = static_cast<std::uint64_t>(
        arg_size(argc, argv, "seed", 20261210));
    const int shard_count = static_cast<int>(
        arg_size(argc, argv, "shards", 0));
    const bool extreme_weights = arg_flag(argc, argv, "extreme-weights");
    const bool shifted = arg_flag(argc, argv, "shift");

    std::vector<double> values(n);
    std::vector<double> weights(n, 1.0);
    std::mt19937_64 rng(seed);
    std::normal_distribution<double> normal(
        shifted || extreme_weights ? 1.0e9 : 0.0,
        shifted || extreme_weights ? 1000.0 : 100.0);

    if (extreme_weights) {
        std::uniform_real_distribution<double> exponent(-120.0, 120.0);
        for (std::size_t i = 0; i < n; ++i) {
            values[i] = normal(rng);
            weights[i] = std::pow(10.0, exponent(rng));
        }
    } else {
        for (std::size_t i = 0; i < n; ++i) values[i] = normal(rng);
    }

    TailRiskSketch sketch(capacity, kDefaultArchiveCapacity, staging);
    const double update_start = now_seconds();
    Status status = sketch.update_batch(values.data(), weights.data(), n);
    if (!status.ok()) {
        std::fprintf(stderr, "update failed: %s (%s)\n",
                     error_code_name(status.code()),
                     status.error().message.c_str());
        return 1;
    }
    Status flush_status = sketch.flush();
    if (!flush_status.ok()) {
        std::fprintf(stderr, "flush failed: %s\n",
                     flush_status.error().message.c_str());
        return 1;
    }
    const double processing_end = now_seconds();
    const double query_start = now_seconds();
    Result<TailRiskEstimate> e999 = sketch.tail_risk(0.999);
    Result<TailRiskEstimate> e9999 = sketch.tail_risk(0.9999);
    const double query_end = now_seconds();

    if (!e999.ok() || !e9999.ok()) {
        std::fprintf(stderr, "query failed\n");
        return 1;
    }

    const double update_seconds = processing_end - update_start;
    std::printf("{\n");
    std::printf("  \"n\": %zu,\n", n);
    std::printf("  \"capacity\": %zu,\n", capacity);
    std::printf("  \"extreme_weights\": %s,\n", extreme_weights ? "true" : "false");
    std::printf("  \"shifted\": %s,\n", shifted ? "true" : "false");
    std::printf("  \"update_seconds\": %.6f,\n", update_seconds);
    std::printf("  \"throughput_million_per_second\": %.3f,\n",
                static_cast<double>(n) / update_seconds / 1.0e6);
    std::printf("  \"query_seconds\": %.6f,\n", query_end - query_start);
    std::printf("  \"resident_bytes\": %zu,\n", sketch.resident_bytes());
    std::printf("  \"segments\": %zu,\n", sketch.segment_count());
    std::printf("  \"q999\": %.12g,\n", e999.value().quantile);
    std::printf("  \"cte999\": %.12g,\n",
                e999.value().conditional_tail_expectation);
    std::printf("  \"q9999\": %.12g,\n", e9999.value().quantile);
    std::printf("  \"cte9999\": %.12g\n",
                e9999.value().conditional_tail_expectation);
    std::printf("}\n");

    if (shard_count > 0) {
        std::vector<TailRiskSketch> shards;
        shards.reserve(static_cast<std::size_t>(shard_count));
        const std::size_t per = n / static_cast<std::size_t>(shard_count);
        const double shard_start = now_seconds();
        for (int s = 0; s < shard_count; ++s) {
            const std::size_t begin = static_cast<std::size_t>(s) * per;
            const std::size_t end =
                s + 1 == shard_count ? n : begin + per;
            TailRiskSketch shard(capacity, kDefaultArchiveCapacity, staging);
            Status shard_status = shard.update_batch(
                values.data() + begin, weights.data() + begin, end - begin);
            shard.flush();
            if (!shard_status.ok()) return 1;
            shards.push_back(std::move(shard));
        }
        TailRiskSketch merged(capacity);
        for (TailRiskSketch& shard : shards) {
            Status merge_status = merged.merge(shard);
            if (!merge_status.ok()) return 1;
        }
        const double shard_end = now_seconds();
        auto m9999 = merged.tail_risk(0.9999);
        std::printf("shard_merge_seconds=%.6f shards=%d merge_q9999=%.12g "
                    "merge_cte9999=%.12g\n",
                    shard_end - shard_start, shard_count,
                    m9999.value().quantile,
                    m9999.value().conditional_tail_expectation);
    }
    return 0;
}
