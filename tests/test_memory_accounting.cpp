#include "test_util.h"

#include "vagg/spill_store.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

vagg::DataChunk makeChunk() {
  vagg::DataChunk chunk;
  auto& key = chunk.addColumn(vagg::Type::Int64);
  auto& value = chunk.addColumn(vagg::Type::Int64);
  auto& text = chunk.addColumn(vagg::Type::String);
  for (std::size_t row = 0; row < 4000; ++row) {
    key.appendInt64(static_cast<std::int64_t>(row % 500));
    if (row % 13 == 0) {
      value.appendNull();
    } else {
      value.appendInt64(static_cast<std::int64_t>(row % 97) - 40);
    }
    if (row % 17 == 0) {
      text.appendNull();
    } else {
      text.appendString("v" + std::to_string(row % 37));
    }
  }
  return chunk;
}

}  // namespace

int main() {
  try {
    const auto chunk = makeChunk();
    const std::size_t limit = 96ULL * 1024ULL;
    vagg::MemorySpillStore store;
    vagg::MemoryPool pool(limit);
    {
      vagg::Aggregator aggregator(
          pool, store, {0},
          {vagg::AggSpec::countStar(), vagg::AggSpec::sum(1),
           vagg::AggSpec::avg(1), vagg::AggSpec::countDistinct(2),
           vagg::AggSpec::min(2), vagg::AggSpec::max(2)});
      aggregator.update(chunk);
      CHECK(aggregator.hasSpilled());
      CHECK(aggregator.spillFlushCount() >= 1);
      auto result = aggregator.finalize();
      const auto rows = result->collectAll();
      CHECK(rows.size() == 500);
    }
    CHECK(pool.used() == 0);
    CHECK(pool.peak() <= limit);

    vagg::MemorySpillStore store_a;
    vagg::MemorySpillStore store_b;
    vagg::MemoryPool pool_a(limit);
    vagg::MemoryPool pool_b(limit);
    {
      vagg::Aggregator left(pool_a, store_a, {0}, {vagg::AggSpec::countStar()});
      vagg::Aggregator right(pool_b, store_b, {0}, {vagg::AggSpec::countStar()});
      left.update(chunk);
      right.update(chunk);
      left.combine(right);
      auto result = left.finalize();
      const auto rows = result->collectAll();
      CHECK(rows.size() == 500);
      for (const auto& row : rows) {
        CHECK(row.aggregates[0].i64 == 16);
      }
    }
    CHECK(pool_a.used() == 0);
    CHECK(pool_b.used() == 0);

    std::cout << "test_memory_accounting passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "test_memory_accounting failed: " << error.what() << '\n';
    return 1;
  }
}
