#include "test_util.h"

#include "vagg/spill_store.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <memory>
#include <vector>

namespace {

constexpr std::size_t kRows = 5000;

vagg::DataChunk makeChunk() {
  vagg::DataChunk chunk;
  auto& key = chunk.addColumn(vagg::Type::Int64);
  auto& value = chunk.addColumn(vagg::Type::Int64);
  for (std::size_t row = 0; row < kRows; ++row) {
    key.appendInt64(static_cast<std::int64_t>(row % 500));
    value.appendInt64(static_cast<std::int64_t>(row));
  }
  return chunk;
}

bool passesBaseline(const vagg::ResultRow& row) {
  return row.aggregates[0].i64 > 5 && row.aggregates[1].i64 > 22600;
}

}  // namespace

int main() {
  try {
    const auto chunk = makeChunk();

    vagg::MemorySpillStore baseline_store;
    vagg::MemoryPool baseline_pool(512ULL * 1024ULL * 1024ULL);
    vagg::Aggregator baseline(baseline_pool, baseline_store, {0},
                              {vagg::AggSpec::countStar(), vagg::AggSpec::sum(1)});
    baseline.update(chunk);
    auto baseline_result = baseline.finalize();
    const auto all_rows = baseline_result->collectAll();
    std::vector<vagg::ResultRow> expected;
    for (const auto& row : all_rows) {
      if (passesBaseline(row)) {
        expected.push_back(row);
      }
    }
    CHECK(!expected.empty());
    CHECK(expected.size() < all_rows.size());

    vagg::MemorySpillStore store;
    const std::size_t limit = 64ULL * 1024ULL;
    vagg::MemoryPool pool(limit);
    vagg::AggregationOptions options;
    options.output_batch_size = 7;
    vagg::Aggregator aggregator(
        pool, store, {0},
        {vagg::AggSpec::countStar(), vagg::AggSpec::sum(1)},
        {vagg::HavingSpec{0, vagg::CompareOp::Gt, 5.0, false},
         vagg::HavingSpec{1, vagg::CompareOp::Gt, 22600.0, false}},
        options);
    aggregator.update(chunk);
    CHECK(aggregator.hasSpilled());
    CHECK(pool.peak() <= limit);
    auto result = aggregator.finalize();

    std::vector<vagg::ResultRow> actual;
    std::size_t batches = 0;
    vagg::DataChunk batch;
    while (result->next(batch)) {
      ++batches;
      CHECK(batch.rowCount() <= 7);
      const auto part = test::chunkToRows(batch, 1);
      for (const auto& row : part) {
        CHECK(row.aggregates[0].i64 > 5);
        CHECK(row.aggregates[1].i64 > 22600);
        actual.push_back(row);
      }
    }
    CHECK(batches > 1);
    CHECK(result->batchesProduced() == batches);
    CHECK(result->exhausted());
    test::requireSameResults(expected, actual);

    std::cout << "test_having_batches passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "test_having_batches failed: " << error.what() << '\n';
    return 1;
  }
}
