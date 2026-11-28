#include "test_util.h"

#include "vagg/spill_store.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <vector>

namespace {

std::vector<vagg::AggSpec> specs() {
  return {vagg::AggSpec::countStar(), vagg::AggSpec::count(1),
          vagg::AggSpec::sum(1),       vagg::AggSpec::min(1),
          vagg::AggSpec::max(1),       vagg::AggSpec::avg(1),
          vagg::AggSpec::countDistinct(1)};
}

std::vector<vagg::ResultRow> aggregate(const vagg::DataChunk& chunk,
                                       const std::vector<int>& keys,
                                       std::size_t limit) {
  vagg::MemorySpillStore store;
  vagg::MemoryPool pool(limit);
  vagg::Aggregator aggregator(pool, store, keys, specs());
  aggregator.update(chunk);
  auto result = aggregator.finalize();
  return result->collectAll();
}

}  // namespace

int main() {
  try {
    vagg::DataChunk chunk;
    auto& key = chunk.addColumn(vagg::Type::Int64);
    auto& value = chunk.addColumn(vagg::Type::Int64);
    for (int row = 0; row < 5; ++row) {
      key.appendNull();
      value.appendNull();
    }
    for (const std::int64_t item : {1, 2, 3}) {
      key.appendNull();
      value.appendInt64(item);
    }
    for (int row = 0; row < 2; ++row) {
      key.appendInt64(1);
      value.appendNull();
    }
    key.appendInt64(2);
    value.appendInt64(10);
    key.appendInt64(2);
    value.appendInt64(20);

    const auto rows = aggregate(chunk, {0}, 512ULL * 1024ULL * 1024ULL);
    CHECK(rows.size() == 3);

    for (const auto& row : rows) {
      const vagg::Scalar& output_key = row.keys[0];
      const auto& aggs = row.aggregates;
      if (output_key.is_null) {
        CHECK(aggs[0].i64 == 8);
        CHECK(aggs[1].i64 == 3);
        CHECK(!aggs[2].is_null && aggs[2].i64 == 6);
        CHECK(!aggs[3].is_null && aggs[3].i64 == 1);
        CHECK(!aggs[4].is_null && aggs[4].i64 == 3);
        CHECK(!aggs[5].is_null && std::fabs(aggs[5].f64 - 2.0) < 1e-12);
        CHECK(aggs[6].i64 == 3);
      } else if (output_key.i64 == 1) {
        CHECK(aggs[0].i64 == 2);
        CHECK(aggs[1].i64 == 0);
        CHECK(aggs[2].is_null);
        CHECK(aggs[3].is_null);
        CHECK(aggs[4].is_null);
        CHECK(aggs[5].is_null);
        CHECK(aggs[6].i64 == 0);
      } else {
        CHECK(output_key.i64 == 2);
        CHECK(aggs[0].i64 == 2);
        CHECK(aggs[1].i64 == 2);
        CHECK(!aggs[2].is_null && aggs[2].i64 == 30);
        CHECK(!aggs[3].is_null && aggs[3].i64 == 10);
        CHECK(!aggs[4].is_null && aggs[4].i64 == 20);
        CHECK(!aggs[5].is_null && std::fabs(aggs[5].f64 - 15.0) < 1e-12);
        CHECK(aggs[6].i64 == 2);
      }
    }

    const auto global = aggregate(chunk, {}, 512ULL * 1024ULL * 1024ULL);
    CHECK(global.size() == 1);
    CHECK(global[0].keys.empty());
    CHECK(global[0].aggregates[0].i64 == 12);
    CHECK(global[0].aggregates[1].i64 == 5);
    CHECK(!global[0].aggregates[2].is_null && global[0].aggregates[2].i64 == 36);
    CHECK(global[0].aggregates[6].i64 == 5);

    {
      vagg::DataChunk composite;
      auto& first = composite.addColumn(vagg::Type::Int64);
      auto& second = composite.addColumn(vagg::Type::String);
      const auto add_row = [&](bool first_null, std::int64_t first_value,
                               bool second_null, const char* second_value) {
        if (first_null) {
          first.appendNull();
        } else {
          first.appendInt64(first_value);
        }
        if (second_null) {
          second.appendNull();
        } else {
          second.appendString(second_value);
        }
      };
      add_row(true, 0, false, "a");
      add_row(true, 0, false, "a");
      add_row(true, 0, true, "");
      add_row(false, 1, false, "a");
      add_row(false, 1, true, "");
      add_row(false, 1, false, "a");
      vagg::MemorySpillStore store;
      vagg::MemoryPool pool(1ULL << 20U);
      vagg::Aggregator aggregator(pool, store, {0, 1},
                                  {vagg::AggSpec::countStar()});
      aggregator.update(composite);
      auto result = aggregator.finalize();
      const auto rows = result->collectAll();
      CHECK(rows.size() == 4);
      for (const auto& row : rows) {
        const bool first_null = row.keys[0].is_null;
        const bool second_null = row.keys[1].is_null;
        const std::int64_t count = row.aggregates[0].i64;
        if (first_null && !second_null) {
          CHECK(row.keys[1].str == "a");
          CHECK(count == 2);
        } else if (first_null && second_null) {
          CHECK(count == 1);
        } else if (!first_null && row.keys[0].i64 == 1 && !second_null) {
          CHECK(row.keys[1].str == "a");
          CHECK(count == 2);
        } else {
          CHECK(!first_null && row.keys[0].i64 == 1 && second_null);
          CHECK(count == 1);
        }
      }
    }

    std::cout << "test_null_edges passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "test_null_edges failed: " << error.what() << '\n';
    return 1;
  }
}
