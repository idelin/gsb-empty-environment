#include "extsort/block_store.hpp"
#include "extsort/sorter.hpp"
#include "extsort/source_sink.hpp"
#include "test_util.hpp"

#include <cstdint>
#include <string>
#include <vector>

using namespace extsort;
using namespace extsort_test;

namespace {

// Source whose largest record still fits in half a page, so the engine can
// always keep its hard-memory-budget guarantee.
std::vector<Record> make_bounded_input(std::size_t n,
                                       std::size_t max_payload) {
    std::vector<Record> input;
    input.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        Record r;
        r.key = random_key(8);
        r.value = random_value(max_payload);
        r.seq = i;
        input.push_back(std::move(r));
    }
    return input;
}

} // namespace

TEST_CASE(peak_engine_memory_within_hard_budget) {
    InMemoryBlockStore store;
    constexpr std::size_t kBudget = 32 * 1024;
    constexpr std::size_t kPage = 1024;
    std::vector<Record> input = make_bounded_input(8000, kPage / 4);

    VectorSource source(input);
    VectorSink sink;
    SortConfig cfg;
    cfg.memory_budget = kBudget;
    cfg.page_size = kPage;
    ExternalSorter sorter(store, cfg);
    SortStats stats;
    sorter.sort(source, sink, &stats);

    CHECK_EQ(sink.out_.size(), input.size());
    // Frames plus at most one output/input page family stay under budget.
    CHECK(stats.peak_engine_bytes <= kBudget);
    CHECK(stats.peak_engine_bytes > 0);
}

TEST_CASE(replacement_selection_doubles_in_memory_run_length) {
    InMemoryBlockStore store;
    constexpr std::size_t kBudget = 16 * 1024;
    constexpr std::size_t kPage = 1024;
    constexpr std::size_t kFrames = kBudget / kPage;

    // Random permutation-style input: textbook case where replacement
    // selection produces runs of about twice the frame capacity.
    std::vector<Record> input;
    constexpr std::size_t n = 4000;
    for (std::size_t i = 0; i < n; ++i)
        input.push_back({random_key(20), "", i});

    VectorSource source(input);
    VectorSink sink;
    SortConfig cfg;
    cfg.memory_budget = kBudget;
    cfg.page_size = kPage;
    ExternalSorter sorter(store, cfg);
    SortStats stats;
    sorter.sort(source, sink, &stats);

    CHECK(stats.initial_runs >= 2);
    const double avg_run =
        static_cast<double>(n) / static_cast<double>(stats.initial_runs);
    CHECK(avg_run > 1.3 * static_cast<double>(kFrames));
}

TEST_CASE(aggregation_sum_min_max_first) {
    InMemoryBlockStore store;
    std::vector<Record> input{
        {"b", encode_i64(10), 0},
        {"a", encode_i64(5), 1},
        {"a", encode_i64(7), 2},
        {"a", encode_i64(-2), 3},
        {"b", encode_i64(-4), 4},
        {"c", encode_i64(100), 5},
    };

    auto run_agg = [&](Aggregate mode) {
        VectorSource src(input);
        VectorSink out;
        SortConfig cfg;
        cfg.memory_budget = 2048;
        cfg.page_size = 256;
        cfg.aggregate = mode;
        ExternalSorter s(store, cfg);
        s.sort(src, out);
        return std::move(out.out_);
    };

    std::vector<Record> sums = run_agg(Aggregate::Sum);
    CHECK_EQ(sums.size(), 3u);
    CHECK_EQ(sums[0].key, std::string("a"));
    CHECK_EQ(decode_i64(sums[0].value), 10);
    CHECK_EQ(sums[1].key, std::string("b"));
    CHECK_EQ(decode_i64(sums[1].value), 6);
    CHECK_EQ(decode_i64(sums[2].value), 100);

    std::vector<Record> mins = run_agg(Aggregate::Min);
    CHECK_EQ(decode_i64(mins[0].value), -2);
    CHECK_EQ(decode_i64(mins[1].value), -4);

    std::vector<Record> maxs = run_agg(Aggregate::Max);
    CHECK_EQ(decode_i64(maxs[0].value), 7);
    CHECK_EQ(decode_i64(maxs[1].value), 10);

    std::vector<Record> firsts = run_agg(Aggregate::First);
    CHECK_EQ(decode_i64(firsts[0].value), 5);
    CHECK_EQ(decode_i64(firsts[1].value), 10);
    CHECK_EQ(firsts[0].seq, 1u);
}

TEST_CASE(top_n_truncates_plain_and_aggregated_output) {
    InMemoryBlockStore store;
    std::vector<Record> input;
    for (std::size_t i = 0; i < 500; ++i)
        input.push_back({random_key(4), encode_i64(1), i});

    VectorSource src(input);
    VectorSink out;
    SortConfig cfg;
    cfg.memory_budget = 4096;
    cfg.page_size = 512;
    cfg.top_n = 7;
    ExternalSorter s(store, cfg);
    s.sort(src, out);
    CHECK_EQ(out.out_.size(), 7u);
    // Output remains globally ordered.
    for (std::size_t i = 1; i < out.out_.size(); ++i)
        CHECK(StableCompare{}(out.out_[i - 1], out.out_[i]));

    VectorSource src2(input);
    VectorSink out2;
    cfg.aggregate = Aggregate::Sum;
    cfg.top_n = 3;
    ExternalSorter s2(store, cfg);
    s2.sort(src2, out2);
    CHECK_EQ(out2.out_.size(), 3u);
}
