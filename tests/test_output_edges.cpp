#include "test_util.h"

#include "vagg/spill_store.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <vector>

int main() {
  try {
    {
      vagg::DataChunk chunk;
      auto& key = chunk.addColumn(vagg::Type::Int64);
      for (const std::int64_t value : {3, 1, 3, 2, 1}) {
        key.appendInt64(value);
      }
      vagg::MemorySpillStore store;
      vagg::MemoryPool pool(1ULL << 20U);
      vagg::AggregationOptions options;
      options.output_batch_size = 2;
      vagg::Aggregator aggregator(pool, store, {0}, {}, options);
      aggregator.update(chunk);
      auto result = aggregator.finalize();
      CHECK(result->keyColumnCount() == 1);
      CHECK(result->aggregateColumnCount() == 0);
      CHECK(result->outputTypes().size() == 1);
      CHECK(result->outputTypes()[0] == vagg::Type::Int64);

      vagg::DataChunk batch;
      CHECK(result->next(batch));
      CHECK(batch.rowCount() == 2);
      CHECK(batch.columnCount() == 1);
      CHECK(result->next(batch));
      CHECK(batch.rowCount() == 1);
      CHECK(!result->next(batch));
      CHECK(batch.rowCount() == 0);
      CHECK(result->exhausted());
      CHECK(result->batchesProduced() == 2);
    }

    {
      vagg::DataChunk chunk;
      chunk.addColumn(vagg::Type::Int64);
      chunk.addColumn(vagg::Type::Int64);
      vagg::MemorySpillStore store;
      vagg::MemoryPool pool(1ULL << 20U);
      vagg::Aggregator aggregator(pool, store, {0},
                                  {vagg::AggSpec::countStar(), vagg::AggSpec::sum(1)});
      aggregator.update(chunk);
      auto result = aggregator.finalize();
      const auto rows = result->collectAll();
      CHECK(rows.empty());
      CHECK(result->outputTypes().size() == 3);
      CHECK(result->outputTypes()[0] == vagg::Type::Int64);
      CHECK(result->outputTypes()[1] == vagg::Type::Int64);
      CHECK(result->outputTypes()[2] == vagg::Type::Int64);
    }

    {
      vagg::DataChunk chunk;
      chunk.addColumn(vagg::Type::Int64);
      vagg::MemorySpillStore store;
      vagg::MemoryPool pool(1ULL << 20U);
      vagg::Aggregator aggregator(
          pool, store, {},
          {vagg::AggSpec::countStar(), vagg::AggSpec::sum(0),
           vagg::AggSpec::avg(0), vagg::AggSpec::countDistinct(0)});
      aggregator.update(chunk);
      auto result = aggregator.finalize();
      const auto rows = result->collectAll();
      CHECK(rows.size() == 1);
      CHECK(rows[0].keys.empty());
      CHECK(rows[0].aggregates[0].i64 == 0);
      CHECK(rows[0].aggregates[1].is_null);
      CHECK(rows[0].aggregates[2].is_null);
      CHECK(rows[0].aggregates[3].i64 == 0);

      vagg::MemorySpillStore store_having;
      vagg::MemoryPool pool_having(1ULL << 20U);
      vagg::Aggregator filtered(
          pool_having, store_having, {},
          {vagg::AggSpec::countStar()},
          {vagg::HavingSpec{0, vagg::CompareOp::Gt, 0.0, false}});
      filtered.update(chunk);
      auto filtered_result = filtered.finalize();
      CHECK(filtered_result->collectAll().empty());
    }

    {
      vagg::DataChunk chunk;
      auto& key = chunk.addColumn(vagg::Type::Int64);
      auto& text = chunk.addColumn(vagg::Type::String);
      key.appendInt64(1);
      text.appendString("x");
      vagg::MemorySpillStore store;
      vagg::MemoryPool pool(1ULL << 20U);
      vagg::Aggregator aggregator(pool, store, {0}, {vagg::AggSpec::sum(1)});
      bool threw = false;
      try {
        aggregator.update(chunk);
      } catch (const std::invalid_argument&) {
        threw = true;
      }
      CHECK(threw);
    }

    {
      vagg::MemorySpillStore store;
      vagg::MemoryPool pool(1ULL << 20U);
      bool threw = false;
      try {
        vagg::Aggregator invalid(pool, store, {0},
                                 {vagg::AggSpec{vagg::AggKind::CountStar, 0}});
        (void)invalid;
      } catch (const std::invalid_argument&) {
        threw = true;
      }
      CHECK(threw);

      vagg::AggregationOptions options;
      options.radix_bits = 0;
      threw = false;
      try {
        vagg::Aggregator invalid(pool, store, {0}, {vagg::AggSpec::countStar()},
                                 options);
        (void)invalid;
      } catch (const std::invalid_argument&) {
        threw = true;
      }
      CHECK(threw);
    }

    {
      vagg::DataChunk empty;
      empty.addColumn(vagg::Type::Int64);
      vagg::DataChunk data;
      auto& value = data.addColumn(vagg::Type::Int64);
      value.appendInt64(1);
      value.appendInt64(2);
      value.appendInt64(3);
      vagg::MemorySpillStore store_a;
      vagg::MemorySpillStore store_b;
      vagg::MemoryPool pool_a(1ULL << 20U);
      vagg::MemoryPool pool_b(1ULL << 20U);
      vagg::Aggregator left(pool_a, store_a, {}, {vagg::AggSpec::countStar()});
      vagg::Aggregator right(pool_b, store_b, {}, {vagg::AggSpec::countStar()});
      left.update(empty);
      right.update(data);
      left.combine(right);
      auto result = left.finalize();
      const auto rows = result->collectAll();
      CHECK(rows.size() == 1);
      CHECK(rows[0].aggregates[0].i64 == 3);
    }

    {
      vagg::DataChunk chunk;
      auto& key = chunk.addColumn(vagg::Type::Int64);
      for (std::int64_t row = 0; row < 8000; ++row) {
        key.appendInt64(row);
      }
      vagg::MemorySpillStore baseline_store;
      vagg::MemoryPool baseline_pool(512ULL * 1024ULL * 1024ULL);
      vagg::Aggregator baseline(baseline_pool, baseline_store, {0}, {});
      baseline.update(chunk);
      auto baseline_result = baseline.finalize();
      const auto expected = baseline_result->collectAll();

      vagg::MemorySpillStore store;
      vagg::MemoryPool pool(96ULL * 1024ULL);
      vagg::Aggregator aggregator(pool, store, {0}, {});
      aggregator.update(chunk);
      CHECK(aggregator.hasSpilled());
      auto result = aggregator.finalize();
      const auto actual = result->collectAll();
      test::requireSameResults(expected, actual);
    }

    {
      vagg::DataChunk chunk;
      auto& key = chunk.addColumn(vagg::Type::Int64);
      for (std::int64_t row = 0; row < 5000; ++row) {
        key.appendInt64(row);
      }
      vagg::MemorySpillStore store;
      vagg::MemoryPool pool(8ULL * 1024ULL);
      vagg::AggregationOptions options;
      options.enable_spilling = false;
      vagg::Aggregator aggregator(pool, store, {0}, {vagg::AggSpec::countStar()},
                                  options);
      bool threw = false;
      try {
        aggregator.update(chunk);
      } catch (const vagg::MemoryLimitExceeded&) {
        threw = true;
      }
      CHECK(threw);
      CHECK(pool.peak() <= pool.limit());
      CHECK(!aggregator.hasSpilled());
    }

    {
      vagg::DataChunk chunk;
      auto& key = chunk.addColumn(vagg::Type::Int64);
      auto& value = chunk.addColumn(vagg::Type::Int64);
      key.appendInt64(9);
      value.appendNull();
      key.appendInt64(9);
      value.appendNull();
      vagg::MemorySpillStore store;
      vagg::MemoryPool pool(1ULL << 20U);
      vagg::Aggregator aggregator(pool, store, {0},
                                  {vagg::AggSpec::countDistinct(1)});
      aggregator.update(chunk);
      auto result = aggregator.finalize();
      const auto rows = result->collectAll();
      CHECK(rows.size() == 1);
      CHECK(rows[0].aggregates[0].i64 == 0);
      CHECK(!rows[0].aggregates[0].is_null);

      bool threw = false;
      try {
        (void)aggregator.finalize();
      } catch (const std::logic_error&) {
        threw = true;
      }
      CHECK(threw);

      threw = false;
      try {
        aggregator.update(chunk);
      } catch (const std::logic_error&) {
        threw = true;
      }
      CHECK(threw);
    }

    std::cout << "test_output_edges passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "test_output_edges failed: " << error.what() << '\n';
    return 1;
  }
}
