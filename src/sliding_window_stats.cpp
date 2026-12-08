#include "gsb/sliding_window_stats.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace gsb {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

}  // namespace

double SlidingWindowStats::quantile_span(std::span<const uint64_t> keys,
                                         double p) noexcept {
    const size_t n = keys.size();
    if (n == 0) {
        return kNaN;
    }
    if (p <= 0.0) {
        return key_value(keys.front());
    }
    if (p >= 1.0) {
        return key_value(keys.back());
    }
    const double h = p * static_cast<double>(n - 1);
    const size_t i = static_cast<size_t>(std::floor(h));
    const double frac = h - static_cast<double>(i);
    const size_t j = (i + 1 < n) ? i + 1 : n - 1;
    const double left = key_value(keys[i]);
    const double right = key_value(keys[j]);
    return left + frac * (right - left);
}

double SlidingWindowStats::quantile_sorted_keys(
    const std::vector<uint64_t>& keys, double p) noexcept {
    return quantile_span(std::span<const uint64_t>(keys.data(), keys.size()),
                         p);
}

// ---------------------------------------------------------------------------
// Order-preserving double <-> uint64 key mapping.
//
// For finite IEEE-754 doubles and +/- infinity (and after -0 normalization),
// the mapped unsigned keys have exactly the same total order as the numeric
// values. This lets every bucket keep a sorted, cache-friendly uint64
// multiset that is trivially selected with integer binary search / sort.
// ---------------------------------------------------------------------------

uint64_t SlidingWindowStats::value_key(double value) noexcept {
    const uint64_t bits = std::bit_cast<uint64_t>(value);
    const uint64_t sign_bit = bits >> 63;
    return bits ^ (sign_bit ? ~uint64_t{0} : (uint64_t{1} << 63));
}

double SlidingWindowStats::key_value(uint64_t key) noexcept {
    // Inverse of value_key: keys with top bit set came from positive values
    // (restore by flipping the sign bit); keys with top bit clear came from
    // negative values (restore by flipping all bits).
    const uint64_t mask =
        (key >> 63) ? (uint64_t{1} << 63) : ~uint64_t{0};
    const uint64_t bits = key ^ mask;
    return std::bit_cast<double>(bits);
}

// Public-ish wrapper used by the file-local helper above.
double SlidingWindowStats::normalize_value(double value) noexcept {
    if (value == 0.0) {
        // Both +0.0 and -0.0 compare equal to zero; assigning the literal
        // positive zero canonicalizes the IEEE-754 sign bit.
        return +0.0;
    }
    if (std::isnan(value)) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    return value;
}

int64_t SlidingWindowStats::floor_div(int64_t value, int64_t divisor) noexcept {
    // C++ integer division truncates toward zero; bucket indices must use
    // mathematical floor so negative timestamps stay in aligned buckets.
    int64_t quotient = value / divisor;
    const int64_t remainder = value % divisor;
    if (remainder != 0 && ((remainder < 0) != (divisor < 0))) {
        --quotient;
    }
    return quotient;
}

void SlidingWindowStats::accumulate_kahan(Bucket& bucket, double value) noexcept {
    if (std::isnan(value)) {
        bucket.has_nan = true;
        bucket.min_value = kNaN;
        bucket.max_value = kNaN;
        return;
    }
    const double y = value - bucket.comp;
    const double t = bucket.sum + y;
    bucket.comp = (t - bucket.sum) - y;
    bucket.sum = t;
    if (value < bucket.min_value) {
        bucket.min_value = value;
    }
    if (value > bucket.max_value) {
        bucket.max_value = value;
    }
}

void SlidingWindowStats::recompute_bucket(Bucket& bucket) {
    bucket.sum = 0.0;
    bucket.comp = 0.0;
    bucket.min_value = std::numeric_limits<double>::infinity();
    bucket.max_value = -std::numeric_limits<double>::infinity();
    bucket.has_nan = false;
    for (const Sample& sample : bucket.raw) {
        accumulate_kahan(bucket, sample.value);
    }
}

// ---------------------------------------------------------------------------
// BucketTable: open-addressing flat hash table with tombstones.
// ---------------------------------------------------------------------------

SlidingWindowStats::BucketTable::BucketTable() {
    slots_.resize(1024);
    mask_ = slots_.size() - 1;
}

SlidingWindowStats::BucketTable::~BucketTable() {
    clear();
}

void SlidingWindowStats::BucketTable::clear() {
    for (Slot& slot : slots_) {
        delete slot.bucket;
        slot.bucket = nullptr;
        slot.key = 0;
        slot.tombstone = false;
    }
    live_ = 0;
    dead_ = 0;
}

SlidingWindowStats::Bucket* SlidingWindowStats::BucketTable::find(
    int64_t key) const {
    size_t index = static_cast<size_t>(static_cast<uint64_t>(key)) & mask_;
    while (true) {
        const Slot& slot = slots_[index];
        if (slot.bucket != nullptr) {
            if (slot.key == key) {
                return slot.bucket;
            }
        } else if (!slot.tombstone) {
            return nullptr;
        }
        index = (index + 1) & mask_;
    }
}

SlidingWindowStats::Bucket* SlidingWindowStats::BucketTable::get_or_create(
    int64_t key) {
    if ((live_ + dead_) * 10 >= slots_.size() * 7) {
        rehash(slots_.size() * 2);
    }

    size_t index = static_cast<size_t>(static_cast<uint64_t>(key)) & mask_;
    size_t first_tombstone = static_cast<size_t>(-1);
    while (true) {
        Slot& slot = slots_[index];
        if (slot.bucket != nullptr) {
            if (slot.key == key) {
                return slot.bucket;
            }
        } else if (slot.tombstone) {
            if (first_tombstone == static_cast<size_t>(-1)) {
                first_tombstone = index;
            }
        } else {
            const size_t position =
                (first_tombstone != static_cast<size_t>(-1))
                    ? first_tombstone
                    : index;
            if (first_tombstone != static_cast<size_t>(-1)) {
                --dead_;
            }
            Slot& target = slots_[position];
            target.key = key;
            target.bucket = new Bucket();
            target.tombstone = false;
            ++live_;
            return target.bucket;
        }
        index = (index + 1) & mask_;
    }
}

void SlidingWindowStats::BucketTable::erase(int64_t key) {
    size_t index = static_cast<size_t>(static_cast<uint64_t>(key)) & mask_;
    while (true) {
        Slot& slot = slots_[index];
        if (slot.bucket != nullptr) {
            if (slot.key == key) {
                delete slot.bucket;
                slot.bucket = nullptr;
                slot.key = 0;
                slot.tombstone = true;
                --live_;
                ++dead_;
                return;
            }
        } else if (!slot.tombstone) {
            return;
        }
        index = (index + 1) & mask_;
    }
}

void SlidingWindowStats::BucketTable::rehash(size_t new_capacity) {
    std::vector<Slot> old_slots;
    old_slots.swap(slots_);
    slots_.assign(new_capacity, Slot{});
    mask_ = new_capacity - 1;
    live_ = 0;
    dead_ = 0;

    for (Slot& old : old_slots) {
        if (old.bucket == nullptr) {
            continue;
        }
        size_t index =
            static_cast<size_t>(static_cast<uint64_t>(old.key)) & mask_;
        while (slots_[index].bucket != nullptr) {
            index = (index + 1) & mask_;
        }
        slots_[index] = old;  // Transfers the owned Bucket pointer.
        ++live_;
    }
}

size_t SlidingWindowStats::BucketTable::live_buckets() const noexcept {
    return live_;
}

size_t SlidingWindowStats::BucketTable::capacity_slots() const noexcept {
    return slots_.size();
}

size_t SlidingWindowStats::BucketTable::bytes() const noexcept {
    size_t total = slots_.capacity() * sizeof(Slot);
    for (const Slot& slot : slots_) {
        if (slot.bucket == nullptr) {
            continue;
        }
        total += sizeof(Bucket);
        total += slot.bucket->raw.capacity() * sizeof(Sample);
        total += slot.bucket->keys.capacity() * sizeof(uint64_t);
    }
    return total;
}

// ---------------------------------------------------------------------------
// SlidingWindowStats
// ---------------------------------------------------------------------------

SlidingWindowStats::SlidingWindowStats(WindowConfig config)
    : config_(config) {
    if (config_.bucket_ticks <= 0) {
        throw std::invalid_argument(
            "gsb::WindowConfig::bucket_ticks must be positive");
    }
}

SlidingWindowStats::SlidingWindowStats(int64_t bucket_ticks)
    : SlidingWindowStats(WindowConfig{bucket_ticks}) {}

SlidingWindowStats::~SlidingWindowStats() = default;

void SlidingWindowStats::insert(int64_t timestamp, double value) {
    // A sample whose event time is already at or below the accepted
    // watermark is expired late data: never retain it, so memory and query
    // results stay consistent even if no further watermark call follows.
    if (timestamp <= watermark_) {
        return;
    }

    const double normalized = normalize_value(value);
    const int64_t bucket_key = floor_div(timestamp, config_.bucket_ticks);

    Bucket* bucket = table_.get_or_create(bucket_key);
    if (bucket->raw.empty()) {
        index_.insert(IndexEntry{bucket_key, bucket});
    }

    bucket->raw.push_back(Sample{timestamp, normalized});

    const uint64_t key = value_key(normalized);
    auto position =
        std::lower_bound(bucket->keys.begin(), bucket->keys.end(), key);
    bucket->keys.insert(position, key);

    accumulate_kahan(*bucket, normalized);
    ++size_;
}

void SlidingWindowStats::compact_boundary_bucket(Bucket& bucket,
                                                 int64_t watermark) {
    size_t write_index = 0;
    uint64_t removed = 0;
    for (size_t read_index = 0; read_index < bucket.raw.size();
         ++read_index) {
        const Sample sample = bucket.raw[read_index];
        if (sample.ts <= watermark) {
            const uint64_t key = value_key(sample.value);
            auto position =
                std::lower_bound(bucket.keys.begin(), bucket.keys.end(), key);
            if (position != bucket.keys.end() && *position == key) {
                bucket.keys.erase(position);
            }
            ++removed;
        } else {
            bucket.raw[write_index++] = sample;
        }
    }
    bucket.raw.resize(write_index);
    size_ -= removed;
    recompute_bucket(bucket);
}

void SlidingWindowStats::advance_watermark(int64_t watermark) {
    if (watermark <= watermark_) {
        return;
    }
    watermark_ = watermark;

    const int64_t width = config_.bucket_ticks;
    const __int128 wm = static_cast<__int128>(watermark);

    for (auto it = index_.begin(); it != index_.end();) {
        const int64_t key = it->key;
        Bucket* bucket = it->bucket;

        const __int128 start = static_cast<__int128>(key) * width;
        const __int128 end = start + static_cast<__int128>(width) - 1;

        if (end <= wm) {
            // The whole bucket's timestamp span is expired: destroy it and
            // release both vectors' backing memory immediately.
            size_ -= bucket->raw.size();
            table_.erase(key);
            it = index_.erase(it);
            continue;
        }
        if (start > wm) {
            // This and every later bucket starts after the watermark.
            break;
        }

        // The watermark cuts through this single boundary bucket. Remove the
        // expired samples precisely (multiset-aware key removal) and rebuild
        // its small aggregate state.
        compact_boundary_bucket(*bucket, watermark);
        if (bucket->raw.empty()) {
            table_.erase(key);
            it = index_.erase(it);
        }
        break;
    }
}

SlidingWindowStats::GatherResult SlidingWindowStats::gather_sorted(
    int64_t from, int64_t to) const {
    GatherResult gather;
    scratch_keys_.clear();

    if (from > to || index_.empty()) {
        return gather;
    }

    const int64_t width = config_.bucket_ticks;
    const int64_t first_key = floor_div(from, width);
    const int64_t last_key = floor_div(to, width);
    const __int128 lo = static_cast<__int128>(from);
    const __int128 hi = static_cast<__int128>(to);

    // Query-level Kahan accumulation. Full buckets contribute their own
    // compensated bucket sum; boundary buckets are summed from filtered raw
    // samples. This keeps the query off the full O(interval) raw walk.
    double sum = 0.0;
    double compensation = 0.0;
    auto kahan_add = [&](double value) {
        const double y = value - compensation;
        const double t = sum + y;
        compensation = (t - sum) - y;
        sum = t;
    };

    const IndexEntry probe{first_key, nullptr};
    auto it = index_.lower_bound(probe);
    size_t full_runs = 0;
    size_t boundary_values = 0;
    for (; it != index_.end(); ++it) {
        const int64_t key = it->key;
        if (key > last_key) {
            break;
        }
        const Bucket* bucket = it->bucket;
        const __int128 start = static_cast<__int128>(key) * width;
        const __int128 end = start + static_cast<__int128>(width) - 1;

        if (start >= lo && end <= hi) {
            // Fully covered bucket: append its already-sorted key multiset.
            ++full_runs;
            scratch_keys_.insert(scratch_keys_.end(), bucket->keys.begin(),
                                 bucket->keys.end());
            kahan_add(bucket->sum);
            if (bucket->has_nan) {
                gather.has_nan = true;
            }
            gather.count += static_cast<uint64_t>(bucket->keys.size());
        } else {
            // Boundary bucket (at most the two endpoint buckets): exact
            // timestamp filtering against the raw log; keys are appended
            // unsorted and ordered once by the radix pass below.
            for (const Sample& sample : bucket->raw) {
                const __int128 ts = static_cast<__int128>(sample.ts);
                if (ts >= lo && ts <= hi) {
                    scratch_keys_.push_back(value_key(sample.value));
                    ++boundary_values;
                    kahan_add(sample.value);
                    if (std::isnan(sample.value)) {
                        gather.has_nan = true;
                    }
                }
            }
        }
    }

    // scratch_keys_ contains exactly the qualifying multiset (full bucket
    // keys appended plus boundary-filtered keys), so its size is the count.
    gather.count = static_cast<uint64_t>(scratch_keys_.size());
    if (gather.count == 0) {
        return gather;
    }
    gather.sum = gather.has_nan ? kNaN : sum;

    // Fast path: the interval is exactly one fully covered bucket, so the
    // appended keys are already sorted. Otherwise order the concatenated
    // multiset with the optimized standard sort (exact for uint64 keys).
    const bool already_sorted = (full_runs == 1 && boundary_values == 0);
    if (!already_sorted) {
        std::sort(scratch_keys_.begin(), scratch_keys_.end());
    }
    gather.min_key = scratch_keys_.front();
    gather.max_key = scratch_keys_.back();
    return gather;
}

WindowStats SlidingWindowStats::query(int64_t from, int64_t to) const {
    WindowStats result;
    const GatherResult gather = gather_sorted(from, to);
    if (gather.count == 0) {
        return result;
    }
    result.count = gather.count;
    result.sum = gather.sum;
    result.min = key_value(gather.min_key);
    result.max = key_value(gather.max_key);
    result.p50 = quantile_sorted_keys(scratch_keys_, 0.50);
    result.p95 = quantile_sorted_keys(scratch_keys_, 0.95);
    result.p99 = quantile_sorted_keys(scratch_keys_, 0.99);
    return result;
}

double SlidingWindowStats::quantile(int64_t from, int64_t to, double p) const {
    const GatherResult gather = gather_sorted(from, to);
    if (gather.count == 0) {
        return kNaN;
    }
    const double clamped = p < 0.0 ? 0.0 : (p > 1.0 ? 1.0 : p);
    return quantile_sorted_keys(scratch_keys_, clamped);
}

void SlidingWindowStats::clear() {
    table_.clear();
    index_.clear();
    scratch_keys_.clear();
    watermark_ = std::numeric_limits<int64_t>::min();
    size_ = 0;
}

uint64_t SlidingWindowStats::size() const noexcept {
    return size_;
}

uint64_t SlidingWindowStats::bucket_count() const noexcept {
    return static_cast<uint64_t>(index_.size());
}

int64_t SlidingWindowStats::watermark() const noexcept {
    return watermark_;
}

size_t SlidingWindowStats::tracked_bytes() const noexcept {
    size_t total = table_.bytes();
    // Approximate std::set node overhead (RB-tree node + IndexEntry).
    total += index_.size() * (sizeof(IndexEntry) + 48);
    total += scratch_keys_.capacity() * sizeof(uint64_t);
    return total;
}

size_t SlidingWindowStats::window_bytes() const noexcept {
    size_t total = table_.bytes();
    total += index_.size() * (sizeof(IndexEntry) + 48);
    return total;
}

std::vector<SlidingWindowStats::BucketInfo>
SlidingWindowStats::bucket_snapshot() const {
    std::vector<BucketInfo> snapshot;
    snapshot.reserve(index_.size());
    for (const IndexEntry& entry : index_) {
        snapshot.push_back(
            BucketInfo{entry.key, static_cast<uint64_t>(entry.bucket->raw.size())});
    }
    return snapshot;
}

}  // namespace gsb
