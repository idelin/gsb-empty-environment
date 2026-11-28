#include "test_util.h"

#include "vagg/spill_store.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <vector>

namespace {

constexpr std::int64_t kGroups = 8000;

vagg::DataChunk makeChunk() {
  vagg::DataChunk chunk;
  auto& key = chunk.addColumn(vagg::Type::Int64);
  auto& value = chunk.addColumn(vagg::Type::Int64);
  auto& measure = chunk.addColumn(vagg::Type::Double);
  for (std::int64_t group = 0; group < kGroups; ++group) {
    for (int repeat = 0; repeat < 3; ++repeat) {
      key.appendInt64(group);
      value.appendInt64(group * 11 - repeat * 3);
      measure.appendDouble(static_cast<double>(group) * 0.125 + repeat * 0.5);
    }
  }
  return chunk;
}

std::vector<vagg::AggSpec> specs() {
  return {vagg::AggSpec::countStar(), vagg::AggSpec::sum(1),
          vagg::AggSpec::min(1),       vagg::AggSpec::max(1),
          vagg::AggSpec::avg(1),       vagg::AggSpec::sum(2),
          vagg::AggSpec::avg(2)};
}

std::vector<vagg::ResultRow> run(const vagg::DataChunk& chunk, std::uint32_t radix_bits,
                                 std::size_t limit, std::size_t& peak) {
  vagg::MemorySpillStore store;
  vagg::MemoryPool pool(limit);
  vagg::AggregationOptions options;
  options.radix_bits = radix_bits;
  vagg::Aggregator aggregator(pool, store, {0}, specs(), options);
  aggregator.update(chunk);
  peak = pool.peak();
  auto result = aggregator.finalize();
  return result->collectAll();
}

}  // namespace

int main() {
  try {
    const auto chunk = makeChunk();
    std::size_t baseline_peak = 0;
    const auto baseline = run(chunk, 6, 512ULL * 1024ULL * 1024ULL, baseline_peak);
    CHECK(baseline.size() == static_cast<std::size_t>(kGroups));

    for (const std::uint32_t radix : {1U, 2U, 4U, 6U, 8U, 10U}) {
      const std::size_t limit = 384ULL * 1024ULL;
      std::size_t peak = 0;
      const auto rows = run(chunk, radix, limit, peak);
      CHECK(peak <= limit);
      test::requireSameResults(baseline, rows);
    }

    std::cout << "test_radix_variants passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "test_radix_variants failed: " << error.what() << '\n';
    return 1;
  }
}
