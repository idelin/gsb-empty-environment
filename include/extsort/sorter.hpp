#pragma once

#include "extsort/block_store.hpp"
#include "extsort/record.hpp"
#include "extsort/source_sink.hpp"

#include <cstddef>
#include <memory>

namespace extsort {

// Streaming pre-aggregation applied while merging records with equal keys.
// Values are interpreted as little-endian signed 64-bit integers for the
// numeric aggregates.
enum class Aggregate {
    None,  // Emit every record (plain stable sort).
    Sum,   // Sum values per key.
    Min,   // Minimum value per key.
    Max,   // Maximum value per key.
    First  // Keep the first (input-order) value per key.
};

struct SortConfig {
    // Hard upper bound on bytes owned by the engine at any instant
    // (in-memory run frames plus merge I/O pages). A single record larger
    // than this is still processed safely: while it alone is in flight the
    // budget may momentarily be exceeded, and everything else is flushed.
    std::size_t memory_budget = 1 << 20;
    // I/O page size used by block readers/writers. Clamped internally so
    // that at least two input pages and one output page fit the budget.
    std::size_t page_size = 4096;
    // Pre-aggregation mode used during the final merge pass.
    Aggregate aggregate = Aggregate::None;
    // When > 0, stop the final output after this many records (or groups
    // when aggregating). Zero means no limit.
    std::size_t top_n = 0;
};

struct SortStats {
    std::size_t initial_runs = 0;   // Runs produced by replacement selection.
    std::size_t merge_rounds = 0;   // Number of K-way merge passes.
    std::size_t merge_fan_in = 0;   // Maximum fan-in used.
    std::size_t records_in = 0;
    std::size_t records_out = 0;
    std::size_t io_page_size = 0;
    std::size_t run_frames = 0;     // Run-generation frame count.
    // Largest amount of engine-owned memory (record frames + I/O pages)
    // observed while running.
    std::size_t peak_engine_bytes = 0;
};

// External stable merge sort over an injectable IBlockStore. The sorter does
// not own the store; callers keep stores (and their temporary files) alive
// for the duration of sort() and destroy them afterwards.
class ExternalSorter {
public:
    ExternalSorter(IBlockStore& store, SortConfig config);
    ~ExternalSorter();

    ExternalSorter(const ExternalSorter&) = delete;
    ExternalSorter& operator=(const ExternalSorter&) = delete;

    // Runs the full pipeline: replacement-selection run generation followed
    // by bounded-fan-in multi-round loser-tree merges, streaming the fully
    // ordered result into `sink`.
    void sort(IRecordSource& source, IRecordSink& sink,
              SortStats* stats = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace extsort
