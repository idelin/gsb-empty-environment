#include "test_util.h"

#include "vagg/spill_store.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <vector>

namespace {

std::uint64_t readKeyValue(const std::uint8_t* key, std::size_t size) {
  if (size < 9 || key[0] != 1) {
    return 0;
  }
  std::uint64_t value = 0;
  for (unsigned index = 0; index < 8; ++index) {
    value |= static_cast<std::uint64_t>(key[1 + index]) << (8U * index);
  }
  return value;
}

struct RunOutput {
  std::vector<vagg::ResultRow> rows;
  bool spilled = false;
  std::size_t peak = 0;
  std::uint32_t depth = 0;
};

RunOutput run(std::size_t limit, std::int64_t groups,
              std::function<std::uint64_t(const std::uint8_t*, std::size_t)> override_hash) {
  vagg::MemorySpillStore store;
  vagg::MemoryPool pool(limit);
  vagg::DataChunk chunk;
  auto& key = chunk.addColumn(vagg::Type::Int64);
  auto& value = chunk.addColumn(vagg::Type::Int64);
  for (std::int64_t row = 0; row < groups; ++row) {
    key.appendInt64(row);
    value.appendInt64(row * 7 - 3);
  }
  vagg::AggregationOptions options;
  options.radix_bits = 6;
  options.hash_override = std::move(override_hash);
  vagg::Aggregator aggregator(
      pool, store, {0},
      {vagg::AggSpec::countStar(), vagg::AggSpec::sum(1), vagg::AggSpec::min(1),
       vagg::AggSpec::max(1), vagg::AggSpec::avg(1)},
      options);
  aggregator.update(chunk);
  RunOutput output;
  output.spilled = aggregator.hasSpilled();
  output.peak = pool.peak();
  auto result = aggregator.finalize();
  output.rows = result->collectAll();
  output.depth = result->maxRecursionDepth();
  return output;
}

RunOutput runStrings(
    std::size_t limit, std::int64_t groups,
    std::function<std::uint64_t(const std::uint8_t*, std::size_t)> override_hash) {
  vagg::MemorySpillStore store;
  vagg::MemoryPool pool(limit);
  vagg::DataChunk chunk;
  auto& key = chunk.addColumn(vagg::Type::String);
  auto& value = chunk.addColumn(vagg::Type::Int64);
  for (std::int64_t row = 0; row < groups; ++row) {
    key.appendString("group_" + std::to_string(row));
    value.appendInt64(row * 13 + 5);
  }
  vagg::AggregationOptions options;
  options.radix_bits = 6;
  options.hash_override = std::move(override_hash);
  vagg::Aggregator aggregator(
      pool, store, {0},
      {vagg::AggSpec::countStar(), vagg::AggSpec::sum(1),
       vagg::AggSpec::min(1), vagg::AggSpec::countDistinct(1)},
      options);
  aggregator.update(chunk);
  RunOutput output;
  output.spilled = aggregator.hasSpilled();
  output.peak = pool.peak();
  auto result = aggregator.finalize();
  output.rows = result->collectAll();
  output.depth = result->maxRecursionDepth();
  return output;
}

}  // namespace

int main() {
  try {
    const std::int64_t groups = 10000;
    const auto baseline = run(512ULL * 1024ULL * 1024ULL, groups, {});
    CHECK(!baseline.spilled);
    CHECK(baseline.rows.size() == static_cast<std::size_t>(groups));

    // Every key clears the top 12 hash bits, so the first three radix levels
    // all route to child zero.  The oversized root partition must recurse
    // until lower bits finally spread the keys.
    const auto zero_high_bits = [](const std::uint8_t* key, std::size_t size) {
      return readKeyValue(key, size) & 0x000FFFFFFFFFFFFFULL;
    };
    const std::size_t skew_limit = 256ULL * 1024ULL;
    const auto skew = run(skew_limit, groups, zero_high_bits);
    CHECK(skew.spilled);
    CHECK(skew.peak <= skew_limit);
    CHECK(skew.depth >= 3);
    test::requireSameResults(baseline.rows, skew.rows);

    // Extreme collision guard: every base hash is literally zero.  Radix bits
    // cannot split anything, so the fallback keyed rehash must take over.
    const auto all_zero = [](const std::uint8_t*, std::size_t) {
      return std::uint64_t{0};
    };
    const std::size_t collision_limit = 30ULL * 1024ULL;
    const auto collision = run(collision_limit, 5000, all_zero);
    CHECK(collision.spilled);
    CHECK(collision.peak <= collision_limit);
    CHECK(collision.depth >= 2);
    const auto small_baseline = run(512ULL * 1024ULL * 1024ULL, 5000, {});
    test::requireSameResults(small_baseline.rows, collision.rows);

    const auto string_baseline = runStrings(512ULL * 1024ULL * 1024ULL, 3000, {});
    const std::size_t string_limit = 12ULL * 1024ULL;
    const auto string_collision = runStrings(string_limit, 3000, all_zero);
    CHECK(string_collision.spilled);
    CHECK(string_collision.peak <= string_limit);
    CHECK(string_collision.depth >= 2);
    test::requireSameResults(string_baseline.rows, string_collision.rows);

    std::cout << "test_skew_recursion passed (skew depth " << skew.depth
              << ", collision depth " << collision.depth << ", string depth "
              << string_collision.depth << ")\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "test_skew_recursion failed: " << error.what() << '\n';
    return 1;
  }
}
