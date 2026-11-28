#include "test_util.h"

#include "vagg/spill_store.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <memory>
#include <vector>

namespace {

constexpr std::int64_t kGroups = 20000;
constexpr std::int64_t kRowsPerGroup = 4;

vagg::DataChunk makeChunk(std::size_t begin, std::size_t end) {
  vagg::DataChunk chunk;
  auto& key = chunk.addColumn(vagg::Type::Int64);
  auto& int_value = chunk.addColumn(vagg::Type::Int64);
  auto& double_value = chunk.addColumn(vagg::Type::Double);
  for (std::size_t row = begin; row < end; ++row) {
    const auto group = static_cast<std::int64_t>(row % static_cast<std::size_t>(kGroups));
    key.appendInt64(group);
    int_value.appendInt64(group * 3 + static_cast<std::int64_t>(row % 7));
    double_value.appendDouble(static_cast<double>(group) * 0.5 +
                              static_cast<double>(row % 11) * 0.125);
  }
  return chunk;
}

std::vector<vagg::ResultRow> run(bool use_file_store, std::size_t limit, bool& spilled,
                                 std::size_t& peak, std::size_t& flushes) {
  std::unique_ptr<vagg::SpillStore> store;
  if (use_file_store) {
    store = std::make_unique<vagg::FileSpillStore>();
  } else {
    store = std::make_unique<vagg::MemorySpillStore>();
  }
  vagg::MemoryPool pool(limit);
  const std::vector<vagg::AggSpec> aggregates = {
      vagg::AggSpec::countStar(), vagg::AggSpec::sum(1), vagg::AggSpec::min(1),
      vagg::AggSpec::max(1), vagg::AggSpec::avg(2)};
  vagg::Aggregator aggregator(pool, *store, {0}, aggregates);
  const std::size_t total_rows = static_cast<std::size_t>(kGroups * kRowsPerGroup);
  const std::size_t batch = 4093;
  for (std::size_t begin = 0; begin < total_rows; begin += batch) {
    const std::size_t end = (std::min)(begin + batch, total_rows);
    aggregator.update(makeChunk(begin, end));
  }
  spilled = aggregator.hasSpilled();
  peak = pool.peak();
  auto result = aggregator.finalize();
  auto rows = result->collectAll();
  flushes = aggregator.spillFlushCount();
  return rows;
}

}  // namespace

int main() {
  try {
    bool baseline_spilled = false;
    std::size_t baseline_peak = 0;
    std::size_t baseline_flushes = 0;
    const auto baseline = run(false, 512ULL * 1024ULL * 1024ULL, baseline_spilled,
                              baseline_peak, baseline_flushes);
    CHECK(!baseline_spilled);
    CHECK(baseline_flushes == 0);
    CHECK(baseline.size() == static_cast<std::size_t>(kGroups));
    const std::size_t limit = baseline_peak / 8U;
    CHECK(limit > 64ULL * 1024ULL);

    for (const bool use_file_store : {false, true}) {
      bool spilled = false;
      std::size_t peak = 0;
      std::size_t flushes = 0;
      const auto spilled_rows = run(use_file_store, limit, spilled, peak, flushes);
      CHECK(spilled);
      CHECK(flushes >= 2);
      CHECK(peak <= limit);
      test::requireSameResults(baseline, spilled_rows);
    }

    std::cout << "test_spill_roundtrip passed (in-memory peak " << baseline_peak
              << ", budget " << limit << ")\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "test_spill_roundtrip failed: " << error.what() << '\n';
    return 1;
  }
}
