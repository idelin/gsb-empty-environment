#include "test_util.h"

#include "vagg/spill_store.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

constexpr std::size_t kRows = 6000;

vagg::DataChunk makeChunk(std::size_t begin, std::size_t end) {
  vagg::DataChunk chunk;
  auto& key_int = chunk.addColumn(vagg::Type::Int64);
  auto& key_string = chunk.addColumn(vagg::Type::String);
  auto& value_int = chunk.addColumn(vagg::Type::Int64);
  auto& value_double = chunk.addColumn(vagg::Type::Double);
  auto& value_string = chunk.addColumn(vagg::Type::String);

  for (std::size_t row = begin; row < end; ++row) {
    if (row % 23 == 0) {
      key_int.appendNull();
    } else {
      key_int.appendInt64(static_cast<std::int64_t>(row % 17));
    }
    if (row % 19 == 0) {
      key_string.appendNull();
    } else {
      key_string.appendString("g" + std::to_string(row % 13));
    }
    if (row % 11 == 0) {
      value_int.appendNull();
    } else {
      value_int.appendInt64(static_cast<std::int64_t>(row % 101) - 50);
    }
    if (row % 13 == 0) {
      value_double.appendNull();
    } else {
      value_double.appendDouble(static_cast<double>(row % 97) * 0.25 - 3.5);
    }
    if (row % 17 == 0) {
      value_string.appendNull();
    } else {
      value_string.appendString("v" + std::to_string(row % 29));
    }
  }
  return chunk;
}

std::vector<vagg::AggSpec> specs() {
  return {vagg::AggSpec::countStar(),
          vagg::AggSpec::count(2),
          vagg::AggSpec::sum(2),
          vagg::AggSpec::min(2),
          vagg::AggSpec::max(2),
          vagg::AggSpec::avg(2),
          vagg::AggSpec::countDistinct(4),
          vagg::AggSpec::min(4),
          vagg::AggSpec::max(4),
          vagg::AggSpec::sum(3),
          vagg::AggSpec::avg(3)};
}

std::vector<vagg::ResultRow> run(std::size_t limit, bool& spilled, std::size_t& peak) {
  vagg::MemorySpillStore store;
  vagg::MemoryPool pool(limit);
  vagg::AggregationOptions options;
  options.output_batch_size = 13;
  vagg::Aggregator aggregator(pool, store, {0, 1}, specs(), options);
  const std::size_t batch = 997;
  for (std::size_t begin = 0; begin < kRows; begin += batch) {
    aggregator.update(makeChunk(begin, (std::min)(begin + batch, kRows)));
  }
  spilled = aggregator.hasSpilled();
  peak = pool.peak();
  auto result = aggregator.finalize();
  return result->collectAll();
}

}  // namespace

int main() {
  try {
    bool baseline_spilled = false;
    std::size_t baseline_peak = 0;
    const auto baseline = run(512ULL * 1024ULL * 1024ULL, baseline_spilled, baseline_peak);
    CHECK(!baseline_spilled);

    bool spilled = false;
    std::size_t peak = 0;
    const std::size_t limit = 320ULL * 1024ULL;
    const auto spilled_rows = run(limit, spilled, peak);
    CHECK(spilled);
    CHECK(peak <= limit);
    test::requireSameResults(baseline, spilled_rows);

    std::cout << "test_null_and_strings passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "test_null_and_strings failed: " << error.what() << '\n';
    return 1;
  }
}
