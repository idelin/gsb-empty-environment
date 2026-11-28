#pragma once

#include "vagg/data_chunk.h"
#include "vagg/memory_pool.h"
#include "vagg/spill_store.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace vagg {

enum class AggKind : std::uint8_t {
  CountStar,
  Count,
  Sum,
  Min,
  Max,
  Avg,
  CountDistinct,
};

enum class CompareOp : std::uint8_t { Eq, Ne, Lt, Le, Gt, Ge };

/// Description of one aggregate output column.
struct AggSpec {
  AggKind kind = AggKind::CountStar;
  int value_column = -1;

  static AggSpec countStar();
  static AggSpec count(int column);
  static AggSpec sum(int column);
  static AggSpec min(int column);
  static AggSpec max(int column);
  static AggSpec avg(int column);
  static AggSpec countDistinct(int column);
};

/// Simple HAVING predicate applied to one aggregate output column.
struct HavingSpec {
  std::size_t aggregate_index = 0;
  CompareOp op = CompareOp::Gt;
  double value = 0.0;
  bool value_is_null = false;
};

struct AggregationOptions {
  /// Number of hash bits used per radix level (1..16).
  std::uint32_t radix_bits = 6;
  /// Target number of rows per emitted DataChunk.
  std::size_t output_batch_size = 1024;
  /// Hard cap on recursive repartition depth.  Exceeding it raises a
  /// ResourceExhausted error instead of looping forever or exhausting memory.
  std::uint32_t max_recursion_depth = 64;
  /// Deterministic seed used to hash encoded group keys.
  std::uint64_t hash_seed = 0x243f6a8885a308d3ULL;
  /// Test hook: replaces the base hash used for the first routing decision.
  /// The recursive collision fallback deliberately ignores this override.
  std::function<std::uint64_t(const std::uint8_t*, std::size_t)> hash_override;
  /// When false, any memory pressure is reported as an error instead of
  /// spilling.  Useful for measuring the fully in-memory baseline.
  bool enable_spilling = true;
};

/// Raised when no legal partitioning strategy can make progress.
class ResourceExhausted : public std::runtime_error {
 public:
  explicit ResourceExhausted(const std::string& message);
};

/// Materialised scalar used by ResultRow (convenience result collection).
struct Scalar {
  Type type = Type::Int64;
  bool is_null = true;
  std::int64_t i64 = 0;
  double f64 = 0.0;
  std::string str;

  static Scalar null(Type type);
  static Scalar fromInt64(std::int64_t value);
  static Scalar fromDouble(double value);
  static Scalar fromString(std::string value);
};

struct ResultRow {
  std::vector<Scalar> keys;
  std::vector<Scalar> aggregates;
};

/// Pull-based result cursor.  Partitions are loaded one at a time, so result
/// iteration never materialises the whole output set.
class AggregationResult {
 public:
  ~AggregationResult();
  AggregationResult(AggregationResult&&) noexcept;
  AggregationResult& operator=(AggregationResult&&) noexcept;
  AggregationResult(const AggregationResult&) = delete;
  AggregationResult& operator=(const AggregationResult&) = delete;

  /// Appends at most `output_batch_size` rows to `out` and returns true when
  /// at least one row was produced.  Returns false once exhausted.
  bool next(DataChunk& out);
  bool nextBatch(DataChunk& out) { return next(out); }
  bool nextChunk(DataChunk& out) { return next(out); }

  /// Drains the cursor into ResultRow objects.
  std::vector<ResultRow> collectAll();

  bool exhausted() const noexcept;
  std::size_t batchesProduced() const noexcept;
  /// Deepest radix level visited while producing results.  Level 1 denotes a
  /// root spill partition; larger values prove recursive repartitioning ran.
  std::uint32_t maxRecursionDepth() const noexcept;
  std::size_t keyColumnCount() const noexcept;
  std::size_t aggregateColumnCount() const noexcept;
  const std::vector<Type>& outputTypes() const noexcept;

 private:
  struct Impl;
  explicit AggregationResult(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;

  friend class Aggregator;
};

/// Memory-bounded vectorised hash aggregation with radix-partitioned spilling.
///
/// The aggregator consumes DataChunks with `update()`, can merge another
/// partial aggregation with `combine()`, and produces a streaming result with
/// `finalize()`.  All group-table memory is charged to the supplied
/// MemoryPool; spilled partition traffic goes through the supplied SpillStore.
class Aggregator {
 public:
  Aggregator(MemoryPool& pool, SpillStore& store, std::vector<int> key_columns,
             std::vector<AggSpec> aggregates, AggregationOptions options = {});

  Aggregator(MemoryPool& pool, SpillStore& store, std::vector<int> key_columns,
             std::vector<AggSpec> aggregates, std::vector<HavingSpec> having,
             AggregationOptions options = {});

  ~Aggregator();
  Aggregator(Aggregator&&) noexcept;
  Aggregator& operator=(Aggregator&&) noexcept;
  Aggregator(const Aggregator&) = delete;
  Aggregator& operator=(const Aggregator&) = delete;

  /// Consume one vector batch.
  void update(const DataChunk& chunk);
  void consume(const DataChunk& chunk) { update(chunk); }

  /// Merge another partial aggregation into this one.  `other` is not consumed
  /// and must outlive the call.
  void combine(Aggregator& other);

  /// Finalise the aggregation and return a streaming result cursor.
  /// The aggregator, pool, and store must outlive the returned cursor.
  std::unique_ptr<AggregationResult> finalize();

  bool hasSpilled() const noexcept;
  std::size_t spilledPartitionCount() const noexcept;
  std::uint64_t spilledBytes() const noexcept;
  /// Number of times the in-memory hash table was flushed to radix partitions.
  std::size_t spillFlushCount() const noexcept;
  std::size_t groupCountInMemory() const noexcept;

  MemoryPool& pool() noexcept;
  const std::vector<Type>& keyTypes() const noexcept;
  const std::vector<Type>& valueTypes() const noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace vagg
