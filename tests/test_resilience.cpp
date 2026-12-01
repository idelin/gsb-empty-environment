#include "extsort/block_store.hpp"
#include "extsort/sorter.hpp"
#include "extsort/source_sink.hpp"
#include "test_util.hpp"

#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>

using namespace extsort;
using namespace extsort_test;

namespace {

// Sink that aborts after a handful of records; every temporary block must
// still be cleaned up afterwards.
class AbortingSink final : public IRecordSink {
public:
    explicit AbortingSink(std::size_t limit) : limit_(limit) {}
    bool emit(const Record&) override {
        ++seen_;
        return seen_ < limit_;
    }

private:
    std::size_t limit_;
    std::size_t seen_ = 0;
};

} // namespace

TEST_CASE(early_sink_abort_leaves_no_temp_files) {
    namespace fs = std::filesystem;
    std::string dir;
    std::vector<Record> input;
    for (std::size_t i = 0; i < 3000; ++i)
        input.push_back({random_key(6), random_value(24), i});
    {
        TempFileBlockStore store;
        dir = store.directory();
        VectorSource source(input);
        AbortingSink sink(5);
        SortConfig cfg;
        cfg.memory_budget = 8192;
        cfg.page_size = 512;
        ExternalSorter sorter(store, cfg);
        sorter.sort(source, sink);
        for (const auto& entry : fs::directory_iterator(dir)) {
            (void)entry;
            CHECK(false); // every block file removed even on early abort
        }
    }
    CHECK(!fs::exists(dir));
}

TEST_CASE(temp_file_store_respects_memory_budget) {
    namespace fs = std::filesystem;
    std::vector<Record> input;
    constexpr std::size_t kBudget = 32 * 1024;
    for (std::size_t i = 0; i < 6000; ++i) {
        Record r;
        r.key = random_key(8);
        r.value = random_value(200);
        r.seq = i;
        input.push_back(std::move(r));
    }
    TempFileBlockStore store;
    VectorSource source(input);
    VectorSink sink;
    SortConfig cfg;
    cfg.memory_budget = kBudget;
    cfg.page_size = 1024;
    ExternalSorter sorter(store, cfg);
    SortStats stats;
    sorter.sort(source, sink, &stats);
    CHECK_EQ(sink.out_.size(), input.size());
    CHECK(stats.peak_engine_bytes <= kBudget);

    std::vector<Record> expected = reference_sorted(input);
    for (std::size_t i = 0; i < expected.size(); ++i)
        CHECK(sink.out_[i] == expected[i]);

    const std::string dir = store.directory();
    for (const auto& entry : fs::directory_iterator(dir)) {
        (void)entry;
        CHECK(false);
    }
}

TEST_CASE(invalid_budget_is_rejected) {
    InMemoryBlockStore store;
    const std::vector<Record> empty;
    VectorSource source(empty);
    VectorSink sink;
    SortConfig cfg;
    cfg.memory_budget = 64;
    bool threw = false;
    try {
        ExternalSorter sorter(store, cfg);
        sorter.sort(source, sink);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}
