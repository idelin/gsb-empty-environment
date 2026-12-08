#include "seqalign/sequence_alignment.hpp"

#include <cstdlib>
#include <cstdio>
#include <limits>
#include <random>
#include <stdexcept>
#include <vector>

using namespace seqalign;

namespace {

int failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "CHECK FAILED %s:%d: %s\n", file, line, expression);
    }
}

#define CHECK(condition) \
    check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

template <class Function>
bool throws_sequence_error(Function function) {
    try {
        function();
    } catch (const SequenceAlignmentError&) {
        return true;
    } catch (...) {
        std::fprintf(stderr, "unexpected exception type\n");
        return false;
    }
    return false;
}

bool same_path(const Alignment& left, const Alignment& right) {
    if (left.score != right.score ||
        left.operations.size() != right.operations.size()) {
        return false;
    }
    for (std::size_t i = 0; i < left.operations.size(); ++i) {
        const EditOperation& x = left.operations[i];
        const EditOperation& y = right.operations[i];
        if (x.kind != y.kind || x.a_index != y.a_index ||
            x.b_index != y.b_index || x.contribution != y.contribution) {
            return false;
        }
    }
    return true;
}

void validate_operations(const std::vector<Symbol>& a,
                         const std::vector<Symbol>& b,
                         const ScoreTable& table,
                         const Alignment& alignment) {
    CHECK(alignment.score ==
          [&] {
              Score sum = 0;
              for (const EditOperation& op : alignment.operations) sum += op.contribution;
              return sum;
          }());

    std::int32_t next_a = 0;
    std::int32_t next_b = 0;
    for (const EditOperation& op : alignment.operations) {
        if (op.kind == OperationKind::Pair) {
            CHECK(op.a_index == next_a);
            CHECK(op.b_index == next_b);
            CHECK(op.contribution ==
                  table.at_unchecked(a[static_cast<std::size_t>(next_a)],
                                     b[static_cast<std::size_t>(next_b)]));
            ++next_a;
            ++next_b;
        } else if (op.kind == OperationKind::ConsumeA) {
            CHECK(op.a_index == next_a);
            CHECK(op.b_index == -1);
            ++next_a;
        } else {
            CHECK(op.a_index == -1);
            CHECK(op.b_index == next_b);
            ++next_b;
        }
    }
    CHECK(next_a == static_cast<std::int32_t>(a.size()));
    CHECK(next_b == static_cast<std::int32_t>(b.size()));
    CHECK(!alignment.operations.empty());
}

void test_empty_and_table_validation() {
    const ScoreTable table = ScoreTable::dna();
    const std::vector<Symbol> empty;
    const std::vector<Symbol> one{0};

    CHECK(throws_sequence_error([&] { alignScore(empty, one, table); }));
    CHECK(throws_sequence_error([&] { alignScore(one, empty, table); }));
    CHECK(throws_sequence_error(
        [&] { alignGlobal(empty, one, table); }));
    CHECK(throws_sequence_error(
        [&] { alignGlobalFullMatrix(one, empty, table); }));

    std::vector<std::vector<Symbol>> batch_a{one, empty};
    std::vector<std::vector<Symbol>> batch_b{one, one};
    CHECK(throws_sequence_error(
        [&] { alignScoreBatch(batch_a, batch_b, table, GapParameters{}, 1); }));

    bool bad_table = false;
    try {
        ScoreTable(2, std::vector<Score>{1, 2, 3});
    } catch (const InvalidScoreError&) {
        bad_table = true;
    }
    CHECK(bad_table);

    bool bad_symbol = false;
    try {
        alignScore(std::vector<Symbol>{9}, one, table);
    } catch (const InvalidScoreError&) {
        bad_symbol = true;
    }
    CHECK(bad_symbol);
}

void test_known_alignments() {
    const ScoreTable identity4 = ScoreTable::identity(4, 2, -1);
    const GapParameters gap{-5, -1};

    const std::vector<Symbol> acgt{0, 1, 2, 3};
    const Alignment identical =
        alignGlobal(acgt, acgt, identity4, AlignmentOptions{});
    CHECK(identical.score == 8);
    CHECK(identical.operations.size() == 4);
    for (const EditOperation& op : identical.operations) {
        CHECK(op.kind == OperationKind::Pair);
        CHECK(op.contribution == 2);
    }
    CHECK(same_path(identical,
                     alignGlobalFullMatrix(acgt, acgt, identity4, gap)));
    validate_operations(acgt, acgt, identity4, identical);

    const ScoreTable gap_table = ScoreTable::identity(4, 2, -100);
    const std::vector<Symbol> acg{0, 1, 2};
    const std::vector<Symbol> ag{0, 2};
    const Alignment one_gap =
        alignGlobal(acg, ag, gap_table, AlignmentOptions{gap, 1, 0});
    CHECK(one_gap.score == -1);
    CHECK(one_gap.operations.size() == 3);
    CHECK(one_gap.operations[0].kind == OperationKind::Pair);
    CHECK(one_gap.operations[0].a_index == 0);
    CHECK(one_gap.operations[1].kind == OperationKind::ConsumeA);
    CHECK(one_gap.operations[1].a_index == 1);
    CHECK(one_gap.operations[1].contribution == -5);
    CHECK(one_gap.operations[2].kind == OperationKind::Pair);
    CHECK(one_gap.operations[2].a_index == 2);
    CHECK(one_gap.operations[2].b_index == 1);
    validate_operations(acg, ag, gap_table, one_gap);
    CHECK(same_path(one_gap,
                    alignGlobalFullMatrix(acg, ag, gap_table, gap)));

    const std::vector<Symbol> acgt_gap{0, 1, 2, 3};
    const std::vector<Symbol> at{0, 3};
    const Alignment two_gap =
        alignGlobal(acgt_gap, at, gap_table, AlignmentOptions{gap, 1, 2});
    CHECK(two_gap.score == -2);
    CHECK(two_gap.operations.size() == 4);
    CHECK(two_gap.operations[1].kind == OperationKind::ConsumeA);
    CHECK(two_gap.operations[1].contribution == -5);
    CHECK(two_gap.operations[2].kind == OperationKind::ConsumeA);
    CHECK(two_gap.operations[2].contribution == -1);
    validate_operations(acgt_gap, at, gap_table, two_gap);
}

void test_random_tie_consistency() {
    std::mt19937 rng(0x2323c6b9U);
    const int block_sizes[] = {0, 1, 2, 3, 5, 8};

    for (int case_index = 0; case_index < 160; ++case_index) {
        const int alphabet = 2 + static_cast<int>(rng() % 3);
        const int n = 1 + static_cast<int>(rng() % 22);
        const int m = 1 + static_cast<int>(rng() % 22);
        std::vector<Symbol> a(static_cast<std::size_t>(n));
        std::vector<Symbol> b(static_cast<std::size_t>(m));
        for (Symbol& symbol : a) symbol = static_cast<Symbol>(rng() % alphabet);
        for (Symbol& symbol : b) symbol = static_cast<Symbol>(rng() % alphabet);

        std::vector<Score> values(static_cast<std::size_t>(alphabet) * alphabet);
        for (Score& value : values) value = static_cast<Score>((rng() % 7) - 3);
        const ScoreTable table(alphabet, std::move(values));
        const GapParameters gap{
            static_cast<Score>(-1 - static_cast<int>(rng() % 5)),
            static_cast<Score>(-(rng() % 3))};

        const Alignment reference =
            alignGlobalFullMatrix(a, b, table, gap);
        validate_operations(a, b, table, reference);

        for (int block : block_sizes) {
            AlignmentOptions options;
            options.gap = gap;
            options.memory_block_rows = static_cast<std::size_t>(block);
            const Alignment memory_engine = alignGlobal(a, b, table, options);
            CHECK(memory_engine.score == reference.score);
            CHECK(same_path(memory_engine, reference));
            validate_operations(a, b, table, memory_engine);
        }

        const Score scalar_score = alignScore(a, b, table, gap);
        CHECK(scalar_score == reference.score);
    }
}

void test_batch_parity() {
    std::mt19937 rng(771);
    const ScoreTable table = ScoreTable::identity(4, 2, -1);
    const GapParameters gap{-5, -1};
    const std::size_t pair_count = 12;
    std::vector<std::vector<Symbol>> batch_a(pair_count);
    std::vector<std::vector<Symbol>> batch_b(pair_count);

    for (std::size_t pair = 0; pair < pair_count; ++pair) {
        const int n = 1 + static_cast<int>(rng() % 40);
        const int m = 1 + static_cast<int>(rng() % 40);
        batch_a[pair].resize(n);
        batch_b[pair].resize(m);
        for (Symbol& symbol : batch_a[pair]) symbol = rng() % 4;
        for (Symbol& symbol : batch_b[pair]) symbol = rng() % 4;
    }

    const std::vector<Score> scores =
        alignScoreBatch(batch_a, batch_b, table, gap, 4);
    CHECK(scores.size() == pair_count);
    for (std::size_t pair = 0; pair < pair_count; ++pair) {
        CHECK(scores[pair] ==
              alignScore(batch_a[pair], batch_b[pair], table, gap));
    }

    AlignmentOptions options;
    options.gap = gap;
    options.batch_threads = 4;
    const std::vector<Alignment> alignments =
        alignBatch(batch_a, batch_b, table, options);
    CHECK(alignments.size() == pair_count);
    for (std::size_t pair = 0; pair < pair_count; ++pair) {
        const Alignment reference =
            alignGlobalFullMatrix(batch_a[pair], batch_b[pair], table, gap);
        CHECK(alignments[pair].score == reference.score);
        CHECK(same_path(alignments[pair], reference));
    }
}

void test_overflow_interception() {
    constexpr Score max_score = std::numeric_limits<Score>::max();
    constexpr Score min_score = std::numeric_limits<Score>::min();

    const ScoreTable extreme_table(2, std::vector<Score>{
        1, max_score, max_score, 1});
    const std::vector<Symbol> cross_a{0, 1};
    const std::vector<Symbol> cross_b{1, 0};
    CHECK(throws_sequence_error(
        [&] { alignScore(cross_a, cross_b, extreme_table, GapParameters{}); }));
    CHECK(throws_sequence_error(
        [&] { alignGlobalFullMatrix(cross_a, cross_b, extreme_table, GapParameters{}); }));

    const ScoreTable mismatch_extreme = ScoreTable::identity(2, 1, min_score);
    const std::vector<Symbol> zeros{0, 0};
    const std::vector<Symbol> ones{1, 1};
    CHECK(throws_sequence_error(
        [&] { alignScore(zeros, ones, mismatch_extreme, GapParameters{}); }));

    const GapParameters extreme_gap{min_score, -1};
    const ScoreTable normal = ScoreTable::identity(2, 1, -1);
    const std::vector<Symbol> a{0, 0};
    const std::vector<Symbol> b{0};
    CHECK(throws_sequence_error(
        [&] { alignScore(a, b, normal, extreme_gap); }));
}

void test_memory_at_4096() {
    constexpr int n = 4096;
    constexpr int m = 4096;
    std::mt19937 rng(4096);
    std::vector<Symbol> a(static_cast<std::size_t>(n));
    std::vector<Symbol> b(static_cast<std::size_t>(m));
    for (Symbol& symbol : a) symbol = static_cast<Symbol>(rng() % 4);
    for (Symbol& symbol : b) symbol = static_cast<Symbol>(rng() % 4);

    const ScoreTable table = ScoreTable::identity(4, 2, -1);
    const GapParameters gap{-5, -1};
    const Score reference_score = alignScore(a, b, table, gap);
    const Alignment alignment = alignGlobal(a, b, table);
    validate_operations(a, b, table, alignment);

    CHECK(alignment.score == reference_score);
    CHECK(alignment.full_matrix_bytes ==
          static_cast<std::size_t>(n + 1) * (m + 1) * sizeof(Score));
    const double reduction = alignment.memory_reduction_ratio();
    std::printf("4096 memory: peak=%zu bytes full=%zu bytes reduction=%.4f "
                "score=%lld operations=%zu\n",
                alignment.peak_working_bytes, alignment.full_matrix_bytes,
                reduction, static_cast<long long>(alignment.score),
                alignment.operations.size());
    CHECK(reduction > 0.95);
    CHECK(alignment.peak_working_bytes * 20 < alignment.full_matrix_bytes);
}

}  // namespace

int main() {
    test_empty_and_table_validation();
    test_known_alignments();
    test_random_tie_consistency();
    test_batch_parity();
    test_overflow_interception();
    test_memory_at_4096();

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return EXIT_FAILURE;
    }
    std::printf("All seqalign tests passed\n");
    return EXIT_SUCCESS;
}
