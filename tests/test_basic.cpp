#include "extsort/block_store.hpp"
#include "extsort/sorter.hpp"
#include "extsort/source_sink.hpp"
#include "test_util.hpp"

#include <filesystem>
#include <string>

using namespace extsort;
using namespace extsort_test;

namespace {

SortStats run_sort(const std::vector<Record>& input,
                   std::vector<Record>& output, SortConfig cfg,
                   IBlockStore& store) {
    VectorSource source(input);
    VectorSink sink;
    ExternalSorter sorter(store, cfg);
    SortStats stats;
    sorter.sort(source, sink, &stats);
    output = std::move(sink.out_);
    return stats;
}

} // namespace

TEST_CASE(empty_input_produces_nothing) {
    InMemoryBlockStore store;
    std::vector<Record> input, output;
    SortConfig cfg;
    cfg.memory_budget = 4096;
    cfg.page_size = 512;
    SortStats stats = run_sort(input, output, cfg, store);
    CHECK(output.empty());
    CHECK_EQ(stats.initial_runs, 0u);
    CHECK_EQ(stats.records_in, 0u);
    CHECK_EQ(store.total_bytes(), 0u);
}

TEST_CASE(single_record_roundtrip) {
    InMemoryBlockStore store;
    std::vector<Record> input{{"alpha", "payload", 0}};
    std::vector<Record> output;
    SortConfig cfg;
    cfg.memory_budget = 4096;
    cfg.page_size = 512;
    SortStats stats = run_sort(input, output, cfg, store);
    CHECK_EQ(output.size(), 1u);
    CHECK(output[0] == input[0]);
    CHECK_EQ(stats.initial_runs, 1u);
}

TEST_CASE(stable_order_matches_stable_sort_random) {
    InMemoryBlockStore store;
    std::vector<Record> input;
    constexpr std::size_t n = 5000;
    // Small key space forces many equal keys, exercising stability.
    for (std::size_t i = 0; i < n; ++i) {
        Record r;
        r.key = random_key(4);
        r.value = "v" + std::to_string(i);
        r.seq = i;
        input.push_back(std::move(r));
    }
    std::vector<Record> expected = reference_sorted(input);

    SortConfig cfg;
    cfg.memory_budget = 16 * 1024;
    cfg.page_size = 1024;
    std::vector<Record> output;
    SortStats stats = run_sort(input, output, cfg, store);

    CHECK_EQ(output.size(), expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        CHECK(output[i] == expected[i]);
    }
    CHECK(stats.initial_runs >= 1);
    CHECK(store.total_bytes() == 0); // all blocks removed after sort
}

TEST_CASE(all_equal_keys_preserve_input_order) {
    InMemoryBlockStore store;
    std::vector<Record> input;
    for (std::size_t i = 0; i < 1000; ++i)
        input.push_back({"same", std::to_string(i), i});
    std::vector<Record> output;
    SortConfig cfg;
    cfg.memory_budget = 4096;
    cfg.page_size = 256;
    run_sort(input, output, cfg, store);
    CHECK_EQ(output.size(), input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        CHECK(output[i].seq == i);
        CHECK(output[i].value == input[i].value);
    }
}

TEST_CASE(temp_file_store_leaves_no_files) {
    namespace fs = std::filesystem;
    std::string dir;
    std::vector<Record> input;
    for (std::size_t i = 0; i < 2000; ++i)
        input.push_back({random_key(6), random_value(32), i});
    {
        TempFileBlockStore store;
        dir = store.directory();
        CHECK(fs::exists(dir));
        VectorSource source(input);
        VectorSink sink;
        SortConfig cfg;
        cfg.memory_budget = 8192;
        cfg.page_size = 512;
        ExternalSorter sorter(store, cfg);
        SortStats stats;
        sorter.sort(source, sink, &stats);
        CHECK_EQ(sink.out_.size(), input.size());
        CHECK(stats.initial_runs >= 2);
        // No block files remain even before destruction.
        for (const auto& entry : fs::directory_iterator(dir)) {
            (void)entry;
            CHECK(false);
        }
    }
    CHECK(!fs::exists(dir)); // directory itself removed on destruction
}
