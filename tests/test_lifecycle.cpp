#include "extsort/block_store.hpp"
#include "extsort/sorter.hpp"
#include "extsort/source_sink.hpp"
#include "test_util.hpp"

#include <cstddef>
#include <vector>

using namespace extsort;
using namespace extsort_test;

namespace {

// Block store wrapper that records the high-water mark of live block
// storage. Intermediate merge blocks must be removed as soon as they are
// consumed, so live storage must never accumulate without bound.
class PeakTrackingStore final : public IBlockStore {
public:
    explicit PeakTrackingStore(IBlockStore& inner) : inner_(inner) {}

    BlockId create_block() override {
        const BlockId id = inner_.create_block();
        ++live_;
        if (live_ > peak_live_) peak_live_ = live_;
        return id;
    }
    std::unique_ptr<IBlockWriter> open_writer(BlockId id,
                                              std::size_t page_size) override {
        return inner_.open_writer(id, page_size);
    }
    std::unique_ptr<IBlockReader> open_reader(BlockId id,
                                              std::size_t page_size) override {
        return inner_.open_reader(id, page_size);
    }
    std::uint64_t block_size(BlockId id) const override {
        return inner_.block_size(id);
    }
    void remove_block(BlockId id) override {
        if (live_ > 0) --live_;
        inner_.remove_block(id);
    }

    std::size_t peak_live() const noexcept { return peak_live_; }
    std::size_t live() const noexcept { return live_; }

private:
    IBlockStore& inner_;
    std::size_t live_ = 0;
    std::size_t peak_live_ = 0;
};

} // namespace

TEST_CASE(intermediate_blocks_are_released_eagerly) {
    InMemoryBlockStore inner;
    PeakTrackingStore store(inner);

    std::vector<Record> input;
    for (std::size_t i = 0; i < 6000; ++i) {
        Record r;
        r.key = random_key(10);
        r.value = random_value(24);
        r.seq = i;
        input.push_back(std::move(r));
    }

    VectorSource source(input);
    VectorSink sink;
    SortConfig cfg;
    cfg.memory_budget = 2048; // tight budget => several merge rounds
    cfg.page_size = 256;
    ExternalSorter sorter(store, cfg);
    SortStats stats;
    sorter.sort(source, sink, &stats);

    CHECK_EQ(sink.out_.size(), input.size());
    CHECK(stats.merge_rounds >= 1);
    CHECK_EQ(store.live(), 0u);
    // During the first merge wave the original run set is still guarded
    // while that wave's outputs are created, so the high-water mark is the
    // initial run count plus the number of groups in one wave. Subsequent
    // waves operate on strictly fewer blocks and cannot exceed this.
    const std::size_t fan_in = std::max(std::size_t{2},
                                        stats.merge_fan_in);
    const std::size_t first_wave_outputs =
        (stats.initial_runs + fan_in - 1) / fan_in;
    CHECK(store.peak_live() <=
          stats.initial_runs + first_wave_outputs);
    CHECK_EQ(inner.total_bytes(), 0u);
}

TEST_CASE(aggregate_output_is_sorted_and_complete) {
    InMemoryBlockStore store;
    std::vector<Record> input;
    for (std::size_t i = 0; i < 3000; ++i) {
        Record r;
        r.key = "g" + std::to_string(i % 25);
        r.value = encode_i64(static_cast<std::int64_t>(i % 7) - 3);
        r.seq = i;
        input.push_back(std::move(r));
    }
    VectorSource source(input);
    VectorSink sink;
    SortConfig cfg;
    cfg.memory_budget = 4096;
    cfg.page_size = 512;
    cfg.aggregate = Aggregate::Sum;
    ExternalSorter sorter(store, cfg);
    sorter.sort(source, sink);

    CHECK_EQ(sink.out_.size(), 25u);
    for (std::size_t i = 1; i < sink.out_.size(); ++i)
        CHECK(sink.out_[i - 1].key < sink.out_[i].key);

    // Cross-check the first group against a direct accumulation.
    std::int64_t expected_g0 = 0;
    for (std::size_t i = 0; i < input.size(); i += 25)
        expected_g0 += decode_i64(input[i].value);
    CHECK_EQ(decode_i64(sink.out_[0].value), expected_g0);
}
