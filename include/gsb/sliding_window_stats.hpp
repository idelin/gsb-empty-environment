// SPDX-License-Identifier: MIT
//
// gsb::SlidingWindowStats
//
// Embeddable, C++20-only (standard library) sliding time-window statistics
// engine. It supports:
//   * out-of-order / non-monotonic int64 timestamps on continuous writes;
//   * watermark-driven batch eviction with immediate memory release;
//   * exact sum / min / max and exact P50 / P95 / P99 (and arbitrary
//     quantiles) over any inclusive sub-interval [from, to];
//   * repeated timestamps (full multiset semantics);
//   * IEEE-754 negative-zero normalization and deterministic NaN handling;
//   * Kahan-compensated float64 summation for numerical stability;
//   * empty / inverted intervals and all-equal skewed series.
//
// The engine is single-threaded; external synchronization is required if a
// instance is shared between threads.

#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <set>
#include <vector>

namespace gsb {

struct WindowConfig {
    // Width of one time bucket in timestamp units (must be > 0).
    //
    // Timestamp keys are floor(ts / bucket_ticks). Choosing a width that
    // keeps roughly 16..256 samples per bucket gives the best write/query
    // balance. The engine is correct for any positive width; width=1 creates
    // one bucket per distinct timestamp.
    int64_t bucket_ticks = 1'000'000;
};

struct WindowStats {
    // Number of samples in the interval. 0 for an empty interval.
    uint64_t count = 0;

    // Kahan-compensated sum of normalized float64 values.
    double sum = 0.0;

    // Exact extrema (NaN when count == 0).
    double min = std::numeric_limits<double>::quiet_NaN();
    double max = std::numeric_limits<double>::quiet_NaN();

    // Linear-interpolated quantiles (numpy "linear" / R type-7 convention):
    //   h = p * (count - 1); i = floor(h); f = h - i;
    //   q = sorted[i] + f * (sorted[i + 1] - sorted[i])
    // NaN when count == 0. Arbitrary p is available via
    // SlidingWindowStats::quantile(from, to, p).
    double p50 = std::numeric_limits<double>::quiet_NaN();
    double p95 = std::numeric_limits<double>::quiet_NaN();
    double p99 = std::numeric_limits<double>::quiet_NaN();
};

class SlidingWindowStats {
public:
    explicit SlidingWindowStats(WindowConfig config = {});
    explicit SlidingWindowStats(int64_t bucket_ticks);

    SlidingWindowStats(const SlidingWindowStats&) = delete;
    SlidingWindowStats& operator=(const SlidingWindowStats&) = delete;
    ~SlidingWindowStats();

    // Insert one sample. Timestamp may be anywhere within int64 range and
    // writes may arrive out of timestamp order. `-0.0` is normalized to
    // `+0.0`; any NaN is canonicalized to a single quiet NaN bit pattern.
    void insert(int64_t timestamp, double value);
    void push(int64_t timestamp, double value) { insert(timestamp, value); }
    void add(int64_t timestamp, double value) { insert(timestamp, value); }

    // Advance the watermark. Every live sample with `timestamp <= watermark`
    // is evicted immediately; whole time buckets are destroyed and their
    // backing memory is returned to the allocator. The watermark is treated
    // as monotonic: a value not greater than the last accepted watermark is
    // a no-op.
    void advance_watermark(int64_t watermark);
    void update_watermark(int64_t watermark) { advance_watermark(watermark); }
    void evict_through(int64_t watermark) { advance_watermark(watermark); }

    // Exact statistics for the inclusive interval [from, to]. If from > to
    // or no live sample matches, count == 0 and the floating fields are
    // NaN / 0.0 as documented in WindowStats.
    WindowStats query(int64_t from, int64_t to) const;
    WindowStats range_stats(int64_t from, int64_t to) const {
        return query(from, to);
    }

    // Convenience: single arbitrary quantile over [from, to].
    double quantile(int64_t from, int64_t to, double p) const;

    // Remove all samples and release all bucket storage.
    void clear();

    // Live sample count across all buckets.
    uint64_t size() const noexcept;

    // Number of non-empty time buckets currently retained.
    uint64_t bucket_count() const noexcept;

    // Last accepted watermark (INT64_MIN before the first advance).
    int64_t watermark() const noexcept;

    // Approximate number of bytes currently owned by the engine's contiguous
    // buffers and hash table (used by the memory-release benchmark).
    size_t tracked_bytes() const noexcept;

    // Bytes owned by the time-bucket storage and the ordered index only
    // (excludes the reusable per-query scratch buffer).
    size_t window_bytes() const noexcept;

    struct BucketInfo {
        int64_t key;
        uint64_t count;
    };
    // Snapshot of live bucket keys and occupancies, sorted by key.
    std::vector<BucketInfo> bucket_snapshot() const;

private:
    struct Sample {
        int64_t ts;
        double value;
    };

    struct Bucket {
        std::vector<Sample> raw;
        // Order-preserving IEEE-754 sort keys (see value_key). Sorted
        // ascending; one entry per sample, so duplicates are retained.
        std::vector<uint64_t> keys;

        double sum = 0.0;   // Kahan running sum
        double comp = 0.0;  // Kahan compensation
        double min_value = std::numeric_limits<double>::infinity();
        double max_value = -std::numeric_limits<double>::infinity();
        bool has_nan = false;
    };

    struct IndexEntry {
        int64_t key;
        Bucket* bucket;
    };

    struct IndexCompare {
        bool operator()(const IndexEntry& lhs, const IndexEntry& rhs) const {
            return lhs.key < rhs.key;
        }
    };

    // Open-addressing flat hash table: key -> owned Bucket*. The hot insert
    // lookup is a contiguous probe with no pointer chasing through nodes.
    class BucketTable {
    public:
        BucketTable();
        ~BucketTable();
        BucketTable(const BucketTable&) = delete;
        BucketTable& operator=(const BucketTable&) = delete;

        Bucket* find(int64_t key) const;
        Bucket* get_or_create(int64_t key);
        void erase(int64_t key);
        void clear();
        size_t live_buckets() const noexcept;
        size_t capacity_slots() const noexcept;
        size_t bytes() const noexcept;

    private:
        struct Slot {
            int64_t key = 0;
            Bucket* bucket = nullptr;
            bool tombstone = false;
        };

        void rehash(size_t new_capacity);
        size_t locate_for_read(int64_t key) const;

        std::vector<Slot> slots_;
        size_t mask_ = 0;
        size_t live_ = 0;
        size_t dead_ = 0;
    };

    static int64_t floor_div(int64_t value, int64_t divisor) noexcept;
    static uint64_t value_key(double value) noexcept;
    static double key_value(uint64_t key) noexcept;
    static double normalize_value(double value) noexcept;
    static void accumulate_kahan(Bucket& bucket, double value) noexcept;
    static void recompute_bucket(Bucket& bucket);
    static double quantile_sorted_keys(const std::vector<uint64_t>& keys,
                                       double p) noexcept;
    static double quantile_span(std::span<const uint64_t> keys,
                                double p) noexcept;
    void compact_boundary_bucket(Bucket& bucket, int64_t watermark);

    struct GatherResult {
        uint64_t count = 0;
        double sum = 0.0;
        uint64_t min_key = std::numeric_limits<uint64_t>::max();
        uint64_t max_key = 0;
        bool has_nan = false;
    };
    GatherResult gather_sorted(int64_t from, int64_t to) const;

    WindowConfig config_;
    BucketTable table_;
    std::set<IndexEntry, IndexCompare> index_;
    int64_t watermark_ = std::numeric_limits<int64_t>::min();
    uint64_t size_ = 0;

    // Reusable scratch for const queries (the engine is single-threaded).
    // scratch_keys_ holds the fully sorted interval keys after gather.
    mutable std::vector<uint64_t> scratch_keys_;
};

}  // namespace gsb
