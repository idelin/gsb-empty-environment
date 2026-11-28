#include "vagg/vagg.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

constexpr std::int64_t kGroups = 30000;
constexpr std::int64_t kRowsPerGroup = 4;

vagg::DataChunk makeChunk(std::size_t begin, std::size_t end) {
  vagg::DataChunk chunk;
  auto& key = chunk.addColumn(vagg::Type::Int64);
  auto& amount = chunk.addColumn(vagg::Type::Int64);
  auto& measure = chunk.addColumn(vagg::Type::Double);
  for (std::size_t row = begin; row < end; ++row) {
    const auto group = static_cast<std::int64_t>(row % static_cast<std::size_t>(kGroups));
    key.appendInt64(group);
    if (row % 29 == 0) {
      amount.appendNull();
    } else {
      amount.appendInt64(group * 3 + static_cast<std::int64_t>(row % 17));
    }
    measure.appendDouble(static_cast<double>(group) * 0.25 +
                         static_cast<double>(row % 13) * 0.125);
  }
  return chunk;
}

struct RunResult {
  std::vector<vagg::ResultRow> rows;
  bool spilled = false;
  std::size_t peak = 0;
  std::size_t flushes = 0;
  std::uint64_t bytes = 0;
  std::uint32_t depth = 0;
};

RunResult run(std::size_t limit) {
  vagg::FileSpillStore store;
  vagg::MemoryPool pool(limit);
  vagg::Aggregator aggregator(
      pool, store, {0},
      {vagg::AggSpec::countStar(), vagg::AggSpec::sum(1), vagg::AggSpec::min(1),
       vagg::AggSpec::max(1), vagg::AggSpec::avg(1), vagg::AggSpec::sum(2)});
  const std::size_t total = static_cast<std::size_t>(kGroups * kRowsPerGroup);
  const std::size_t batch = 8191;
  for (std::size_t begin = 0; begin < total; begin += batch) {
    aggregator.update(makeChunk(begin, (std::min)(begin + batch, total)));
  }
  RunResult result;
  result.spilled = aggregator.hasSpilled();
  result.peak = pool.peak();
  result.flushes = aggregator.spillFlushCount();
  result.bytes = aggregator.spilledBytes();
  auto cursor = aggregator.finalize();
  result.rows = cursor->collectAll();
  result.depth = cursor->maxRecursionDepth();
  return result;
}

}  // namespace

int main() {
  const auto baseline = run(512ULL * 1024ULL * 1024ULL);
  const std::size_t budget = baseline.peak / 8U;
  const auto spilled = run(budget);

  std::printf("baseline: rows=%zu peak=%zu spilled=%s\n", baseline.rows.size(),
              baseline.peak, baseline.spilled ? "yes" : "no");
  std::printf("bounded : rows=%zu peak=%zu budget=%zu spilled=%s flushes=%zu "
              "bytes=%llu depth=%u\n",
              spilled.rows.size(), spilled.peak, budget, spilled.spilled ? "yes" : "no",
              spilled.flushes, static_cast<unsigned long long>(spilled.bytes),
              spilled.depth);

  if (baseline.rows.size() != spilled.rows.size()) {
    std::fprintf(stderr, "row-count mismatch\n");
    return 1;
  }
  std::map<std::int64_t, const vagg::ResultRow*> baseline_by_key;
  for (const auto& row : baseline.rows) {
    baseline_by_key.emplace(row.keys[0].i64, &row);
  }
  for (const auto& row : spilled.rows) {
    const auto found = baseline_by_key.find(row.keys[0].i64);
    if (found == baseline_by_key.end() ||
        found->second->aggregates[0].i64 != row.aggregates[0].i64 ||
        found->second->aggregates[1].i64 != row.aggregates[1].i64) {
      std::fprintf(stderr, "result mismatch for group %lld\n",
                   static_cast<long long>(row.keys[0].i64));
      return 1;
    }
  }
  std::printf("per-key verification: OK\n");
  return 0;
}
