#include "test_util.h"

#include "vagg/spill_store.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <vector>

namespace {

constexpr std::int64_t kGroups = 12000;
constexpr std::int64_t kRowsPerGroup = 3;

vagg::DataChunk makeChunk(std::size_t begin, std::size_t end, std::size_t stride) {
  vagg::DataChunk chunk;
  auto& key = chunk.addColumn(vagg::Type::Int64);
  auto& value = chunk.addColumn(vagg::Type::Int64);
  auto& distinct = chunk.addColumn(vagg::Type::Int64);
  for (std::size_t row = begin; row < end; ++row) {
    if ((row % stride) != (begin % stride)) {
      continue;
    }
    const auto group = static_cast<std::int64_t>(row % static_cast<std::size_t>(kGroups));
    key.appendInt64(group);
    if (row % 17 == 0) {
      value.appendNull();
    } else {
      value.appendInt64(group * 5 + static_cast<std::int64_t>(row % 9));
    }
    distinct.appendInt64(group % 31);
  }
  return chunk;
}

std::vector<vagg::AggSpec> specs() {
  return {vagg::AggSpec::countStar(), vagg::AggSpec::count(1),
          vagg::AggSpec::sum(1),       vagg::AggSpec::min(1),
          vagg::AggSpec::max(1),       vagg::AggSpec::avg(1),
          vagg::AggSpec::countDistinct(2)};
}

}  // namespace

int main() {
  try {
    const std::size_t total_rows = static_cast<std::size_t>(kGroups * kRowsPerGroup);

    vagg::MemorySpillStore baseline_store;
    vagg::MemoryPool baseline_pool(512ULL * 1024ULL * 1024ULL);
    vagg::Aggregator single(baseline_pool, baseline_store, {0}, specs());
    single.update(makeChunk(0, total_rows, 1));
    auto single_result = single.finalize();
    const auto expected = single_result->collectAll();
    CHECK(expected.size() == static_cast<std::size_t>(kGroups));

    const std::size_t limit = 192ULL * 1024ULL;
    vagg::MemorySpillStore store_a;
    vagg::MemorySpillStore store_b;
    vagg::MemoryPool pool_a(limit);
    vagg::MemoryPool pool_b(limit);
    vagg::AggregationOptions options_a;
    options_a.hash_seed = 0x123456789abcdefULL;
    vagg::AggregationOptions options_b;
    options_b.hash_seed = 0xfedcba987654321ULL;
    vagg::Aggregator left(pool_a, store_a, {0}, specs(), options_a);
    vagg::Aggregator right(pool_b, store_b, {0}, specs(), options_b);
    left.update(makeChunk(0, total_rows, 2));
    right.update(makeChunk(1, total_rows, 2));
    CHECK(left.hasSpilled());
    CHECK(right.hasSpilled());
    left.combine(right);
    CHECK(left.hasSpilled());
    CHECK(pool_a.peak() <= limit);
    CHECK(pool_b.peak() <= limit);
    auto combined_result = left.finalize();
    test::requireSameResults(expected, combined_result->collectAll());

    // Also verify the in-memory two-phase path.
    vagg::MemorySpillStore mem_a;
    vagg::MemorySpillStore mem_b;
    vagg::MemoryPool big_a(512ULL * 1024ULL * 1024ULL);
    vagg::MemoryPool big_b(512ULL * 1024ULL * 1024ULL);
    vagg::Aggregator mem_left(big_a, mem_a, {0}, specs());
    vagg::Aggregator mem_right(big_b, mem_b, {0}, specs());
    mem_left.update(makeChunk(0, total_rows, 2));
    mem_right.update(makeChunk(1, total_rows, 2));
    CHECK(!mem_left.hasSpilled());
    CHECK(!mem_right.hasSpilled());
    mem_left.combine(mem_right);
    CHECK(!mem_left.hasSpilled());
    auto mem_result = mem_left.finalize();
    test::requireSameResults(expected, mem_result->collectAll());

    std::cout << "test_two_phase passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "test_two_phase failed: " << error.what() << '\n';
    return 1;
  }
}
