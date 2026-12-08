#include "seqalign/sequence_alignment.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <limits>
#include <numeric>
#include <random>
#include <string>
#include <vector>

using namespace seqalign;

namespace {

double seconds_since(const std::chrono::steady_clock::time_point& start,
                     const std::chrono::steady_clock::time_point& stop) {
    return std::chrono::duration<double>(stop - start).count();
}

std::vector<std::vector<Symbol>> make_batch(int pairs, int length,
                                             std::uint32_t seed) {
    std::mt19937 rng(seed);
    std::vector<std::vector<Symbol>> a(static_cast<std::size_t>(pairs));
    std::vector<std::vector<Symbol>> b(static_cast<std::size_t>(pairs));
    for (int pair = 0; pair < pairs; ++pair) {
        a[pair].resize(static_cast<std::size_t>(length));
        b[pair].resize(static_cast<std::size_t>(length));
        for (Symbol& symbol : a[pair]) symbol = static_cast<Symbol>(rng() % 4);
        for (Symbol& symbol : b[pair]) symbol = static_cast<Symbol>(rng() % 4);
    }
    return a;
}

std::vector<std::vector<Symbol>> make_batch_b(int pairs, int length,
                                               std::uint32_t seed) {
    std::mt19937 rng(seed + 0x9e3779b9U);
    std::vector<std::vector<Symbol>> b(static_cast<std::size_t>(pairs));
    for (int pair = 0; pair < pairs; ++pair) {
        b[pair].resize(static_cast<std::size_t>(length));
        for (Symbol& symbol : b[pair]) symbol = static_cast<Symbol>(rng() % 4);
    }
    return b;
}

bool validate_alignment(const std::vector<Symbol>& a,
                        const std::vector<Symbol>& b,
                        const Alignment& alignment) {
    Score contribution_sum = 0;
    std::int32_t next_a = 0;
    std::int32_t next_b = 0;
    for (const EditOperation& op : alignment.operations) {
        contribution_sum += op.contribution;
        if (op.kind == OperationKind::Pair) {
            if (op.a_index != next_a || op.b_index != next_b) return false;
            ++next_a;
            ++next_b;
        } else if (op.kind == OperationKind::ConsumeA) {
            if (op.a_index != next_a || op.b_index != -1) return false;
            ++next_a;
        } else {
            if (op.a_index != -1 || op.b_index != next_b) return false;
            ++next_b;
        }
    }
    return contribution_sum == alignment.score &&
           next_a == static_cast<std::int32_t>(a.size()) &&
           next_b == static_cast<std::int32_t>(b.size());
}

int run_score_benchmark(int pairs, int length, int threads, int rounds) {
    const ScoreTable table = ScoreTable::identity(4, 2, -1);
    const GapParameters gap{-5, -1};
    std::vector<std::vector<Symbol>> a = make_batch(pairs, length, 0x1234567U);
    std::vector<std::vector<Symbol>> b =
        make_batch_b(pairs, length, 0x1234567U);

    const Score reference_first = alignScore(a[0], b[0], table, gap);
    std::vector<Score> warm_scores =
        alignScoreBatch(a, b, table, gap, threads);
    if (warm_scores.empty() || warm_scores[0] != reference_first) {
        std::fprintf(stderr,
                     "score batch validation failed: batch=%lld reference=%lld\n",
                     static_cast<long long>(warm_scores.empty() ? 0 : warm_scores[0]),
                     static_cast<long long>(reference_first));
        return 2;
    }

    const double cells = static_cast<double>(pairs) * length * length;
    double best_seconds = std::numeric_limits<double>::infinity();
    Score checksum = 0;

    std::printf("score benchmark: pairs=%d length=%d threads=%d rounds=%d "
                "cells=%llu\n",
                pairs, length, threads, rounds,
                static_cast<unsigned long long>(
                    static_cast<std::uint64_t>(pairs) * length * length));

    for (int round = 0; round < rounds; ++round) {
        const auto start = std::chrono::steady_clock::now();
        std::vector<Score> scores =
            alignScoreBatch(a, b, table, gap, threads);
        const auto stop = std::chrono::steady_clock::now();
        const double seconds = seconds_since(start, stop);
        const double gcups = cells / seconds / 1.0e9;
        best_seconds = std::min(best_seconds, seconds);
        for (Score score : scores) checksum += score;
        std::printf("round=%d seconds=%.6f GCUPS=%.3f\n", round, seconds, gcups);
    }

    const double best_gcups = cells / best_seconds / 1.0e9;
    std::printf("BEST score throughput: %.3f GCUPS (checksum=%lld)\n",
                best_gcups, static_cast<long long>(checksum));
    std::printf("TARGET: >= 15.000 GCUPS\n");
    if (std::getenv("SEQALIGN_REQUIRE_GCUPS") != nullptr && best_gcups < 15.0) {
        std::fprintf(stderr, "performance target not met\n");
        return 3;
    }
    return 0;
}

int run_trace_benchmark(int length, int rounds) {
    const ScoreTable table = ScoreTable::identity(4, 2, -1);
    const AlignmentOptions options{};
    std::vector<std::vector<Symbol>> a_batch = make_batch(1, length, 0xABCDEFU);
    std::vector<std::vector<Symbol>> b_batch = make_batch_b(1, length, 0xABCDEFU);
    const std::vector<Symbol>& a = a_batch[0];
    const std::vector<Symbol>& b = b_batch[0];

    const Score reference_score = alignScore(a, b, table, options.gap);
    Alignment warm = alignGlobal(a, b, table, options);
    if (!validate_alignment(a, b, warm) || warm.score != reference_score) {
        std::fprintf(stderr, "trace warm validation failed\n");
        return 2;
    }

    double best_seconds = std::numeric_limits<double>::infinity();
    Alignment best_alignment;
    for (int round = 0; round < rounds; ++round) {
        const auto start = std::chrono::steady_clock::now();
        Alignment alignment = alignGlobal(a, b, table, options);
        const auto stop = std::chrono::steady_clock::now();
        const double seconds = seconds_since(start, stop);
        const std::size_t operation_count = alignment.operations.size();
        const Score alignment_score = alignment.score;
        if (!validate_alignment(a, b, alignment) ||
            alignment_score != reference_score) {
            std::fprintf(stderr, "trace validation failed on round %d\n", round);
            return 2;
        }
        if (seconds < best_seconds) {
            best_seconds = seconds;
            best_alignment = std::move(alignment);
        }
        const double gcups =
            static_cast<double>(length) * length / seconds / 1.0e9;
        std::printf("trace round=%d seconds=%.6f score=%lld ops=%zu "
                    "effective_GCUPS=%.3f\n",
                    round, seconds,
                    static_cast<long long>(alignment_score),
                    operation_count, gcups);
    }

    const double reduction = best_alignment.memory_reduction_ratio();
    std::printf("TRACE memory: peak=%zu bytes full_int64_matrix=%zu bytes "
                "reduction=%.4f (%.2f%%)\n",
                best_alignment.peak_working_bytes,
                best_alignment.full_matrix_bytes, reduction,
                reduction * 100.0);
    std::printf("TRACE best seconds=%.6f effective GCUPS=%.3f path_ops=%zu\n",
                best_seconds,
                static_cast<double>(length) * length / best_seconds / 1.0e9,
                best_alignment.operations.size());
    if (reduction <= 0.95) {
        std::fprintf(stderr, "memory reduction target not met: %.2f%%\n",
                     reduction * 100.0);
        if (std::getenv("SEQALIGN_REQUIRE_MEMORY") != nullptr) return 4;
    }
    return 0;
}

void print_usage(const char* program) {
    std::printf("Usage: %s [score|trace|all] [pairs] [length] [threads] [rounds]\n",
                program);
    std::printf("Defaults: score 48 4096 8 3; trace ignores pairs/threads.\n");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && (std::string(argv[1]) == "--help" ||
                     std::string(argv[1]) == "-h")) {
        print_usage(argv[0]);
        return 0;
    }

    const std::string mode = argc > 1 ? argv[1] : "score";
    const int pairs = argc > 2 ? std::atoi(argv[2]) : 48;
    const int length = argc > 3 ? std::atoi(argv[3]) : 4096;
    const int threads = argc > 4 ? std::atoi(argv[4]) : 8;
    const int rounds = argc > 5 ? std::atoi(argv[5]) : 5;

    if (length <= 0 || pairs <= 0 || rounds <= 0 || threads <= 0) {
        std::fprintf(stderr, "invalid benchmark arguments\n");
        print_usage(argv[0]);
        return 1;
    }

    int status = 0;
    if (mode == "score") {
        status = run_score_benchmark(pairs, length, threads, rounds);
    } else if (mode == "trace") {
        status = run_trace_benchmark(length, rounds);
    } else if (mode == "all") {
        status = run_score_benchmark(pairs, length, threads, rounds);
        if (status == 0) status = run_trace_benchmark(length, std::max(1, rounds));
    } else {
        std::fprintf(stderr, "unknown mode: %s\n", mode.c_str());
        print_usage(argv[0]);
        return 1;
    }
    return status;
}
