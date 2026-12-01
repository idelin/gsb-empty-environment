#include "extsort/block_store.hpp"
#include "extsort/sorter.hpp"
#include "extsort/source_sink.hpp"
#include "test_util.hpp"

#include <string>

using namespace extsort;
using namespace extsort_test;

namespace {

std::vector<Record> sort_with(IBlockStore& store,
                              const std::vector<Record>& input,
                              SortConfig cfg, SortStats& stats) {
    VectorSource source(input);
    VectorSink sink;
    ExternalSorter sorter(store, cfg);
    sorter.sort(source, sink, &stats);
    return std::move(sink.out_);
}

} // namespace

TEST_CASE(oversized_record_does_not_crash) {
    InMemoryBlockStore store;
    std::vector<Record> input;
    for (std::size_t i = 0; i < 50; ++i)
        input.push_back({"k" + std::to_string(i), "small", i});
    // A record roughly four times the whole memory budget.
    Record huge;
    huge.key = "huge";
    huge.value = std::string(8192, 'X');
    huge.seq = 50;
    input.push_back(std::move(huge));
    for (std::size_t i = 51; i < 80; ++i)
        input.push_back({"z" + std::to_string(i), "tail", i});

    SortConfig cfg;
    cfg.memory_budget = 2048;
    cfg.page_size = 256;
    SortStats stats;
    std::vector<Record> output = sort_with(store, input, cfg, stats);
    CHECK_EQ(output.size(), input.size());

    std::vector<Record> expected = reference_sorted(input);
    for (std::size_t i = 0; i < expected.size(); ++i)
        CHECK(output[i] == expected[i]);
    CHECK_EQ(store.total_bytes(), 0u);
}

TEST_CASE(tiny_budget_forces_two_way_merges) {
    InMemoryBlockStore store;
    std::vector<Record> input;
    for (std::size_t i = 0; i < 800; ++i)
        input.push_back({random_key(5), random_value(16), i});

    SortConfig cfg;
    cfg.memory_budget = 256;      // minimum accepted budget
    cfg.page_size = 4096;         // must be clamped to budget/3
    SortStats stats;
    std::vector<Record> output = sort_with(store, input, cfg, stats);
    CHECK_EQ(output.size(), input.size());
    CHECK(stats.io_page_size <= cfg.memory_budget / 3);
    CHECK_EQ(stats.merge_fan_in, 2u);
    CHECK(stats.merge_rounds >= 1);

    std::vector<Record> expected = reference_sorted(input);
    for (std::size_t i = 0; i < expected.size(); ++i)
        CHECK(output[i] == expected[i]);
}

TEST_CASE(large_random_matches_stable_sort) {
    InMemoryBlockStore store;
    std::vector<Record> input;
    constexpr std::size_t n = 20000;
    for (std::size_t i = 0; i < n; ++i) {
        Record r;
        r.key = random_key(12);
        r.value = random_value(48);
        r.seq = i;
        input.push_back(std::move(r));
    }
    std::vector<Record> expected = reference_sorted(input);

    SortConfig cfg;
    cfg.memory_budget = 32 * 1024;
    cfg.page_size = 2048;
    SortStats stats;
    std::vector<Record> output = sort_with(store, input, cfg, stats);
    CHECK_EQ(output.size(), n);
    for (std::size_t i = 0; i < n; ++i)
        CHECK(output[i] == expected[i]);
    CHECK_EQ(store.total_bytes(), 0u);
}

TEST_CASE(zero_length_values_and_keys_survive) {
    InMemoryBlockStore store;
    std::vector<Record> input{
        {"", "", 0}, {"", "a", 1}, {"b", "", 2}, {"b", "c", 3}};
    SortConfig cfg;
    cfg.memory_budget = 1024;
    cfg.page_size = 128;
    SortStats stats;
    std::vector<Record> output = sort_with(store, input, cfg, stats);
    std::vector<Record> expected = reference_sorted(input);
    CHECK_EQ(output.size(), expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i)
        CHECK(output[i] == expected[i]);
}
