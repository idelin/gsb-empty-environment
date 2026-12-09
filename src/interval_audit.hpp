#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace interval_audit {

using int64_t = std::int64_t;
using uint64_t = std::uint64_t;
using int32_t = std::int32_t;
using uint32_t = std::uint32_t;

inline constexpr uint64_t SIGN_BIT = 1ULL << 63;
inline constexpr uint32_t BLOCK_TARGET = 64;
inline constexpr uint32_t BLOCK_SPLIT_AT = 128;

inline uint64_t map_timestamp(int64_t value) noexcept {
    return static_cast<uint64_t>(value) ^ SIGN_BIT;
}

inline int64_t unmap_timestamp(uint64_t key) noexcept {
    uint64_t raw = key ^ SIGN_BIT;
    int64_t value;
    std::memcpy(&value, &raw, sizeof(value));
    return value;
}

class IntervalError : public std::runtime_error {
public:
    explicit IntervalError(const std::string& message) : std::runtime_error(message) {}
};

class InvalidIntervalError : public IntervalError {
public:
    explicit InvalidIntervalError(const std::string& message)
        : IntervalError(message) {}
};

struct IntervalInput {
    int64_t start;
    int64_t end;
    int64_t weight;
};

struct AuditResult {
    int64_t max_weight = 0;
    int64_t peak_time = 0;
    uint64_t covered_duration = 0;
    int64_t overlap_count = 0;
};

template <typename T>
class ChunkArray {
public:
    ChunkArray() = default;
    explicit ChunkArray(uint32_t capacity)
        : data_(new T[capacity]), size_(0), capacity_(capacity) {}

    ~ChunkArray() { delete[] data_; }

    ChunkArray(const ChunkArray&) = delete;
    ChunkArray& operator=(const ChunkArray&) = delete;

    ChunkArray(ChunkArray&& other) noexcept
        : data_(other.data_), size_(other.size_), capacity_(other.capacity_) {
        other.data_ = nullptr;
        other.size_ = 0;
        other.capacity_ = 0;
    }

    ChunkArray& operator=(ChunkArray&& other) noexcept {
        if (this != &other) {
            delete[] data_;
            data_ = other.data_;
            size_ = other.size_;
            capacity_ = other.capacity_;
            other.data_ = nullptr;
            other.size_ = 0;
            other.capacity_ = 0;
        }
        return *this;
    }

    T& operator[](uint32_t index) noexcept { return data_[index]; }
    const T& operator[](uint32_t index) const noexcept { return data_[index]; }

    T* data() noexcept { return data_; }
    const T* data() const noexcept { return data_; }
    uint32_t size() const noexcept { return size_; }

    void push_back(T value) {
        if (size_ == capacity_) grow(size_ + 1);
        data_[size_++] = value;
    }

    void insert(uint32_t position, T value) {
        if (size_ == capacity_) grow(size_ + 1);
        std::memmove(data_ + position + 1, data_ + position,
                     static_cast<size_t>(size_ - position) * sizeof(T));
        data_[position] = value;
        ++size_;
    }

    void truncate(uint32_t new_size) noexcept { size_ = new_size; }

private:
    void grow(uint32_t needed) {
        uint32_t new_capacity = capacity_ == 0 ? 16 : capacity_ + 8;
        if (new_capacity < needed) new_capacity = needed;
        T* new_data = new T[new_capacity];
        if (data_ != nullptr) {
            std::memcpy(new_data, data_, static_cast<size_t>(size_) * sizeof(T));
            delete[] data_;
        }
        data_ = new_data;
        capacity_ = new_capacity;
    }

    T* data_ = nullptr;
    uint32_t size_ = 0;
    uint32_t capacity_ = 0;
};

struct Stat {
    int64_t max_weight = std::numeric_limits<int64_t>::min();
    uint64_t earliest = 0;
    uint64_t total_length = 0;
    int32_t min_cover = std::numeric_limits<int32_t>::max();
    uint64_t min_cover_length = 0;
};

inline bool stat_empty(const Stat& stat) noexcept {
    return stat.min_cover == std::numeric_limits<int32_t>::max();
}

inline Stat combine_stats(const Stat& left, const Stat& right) noexcept {
    if (stat_empty(left)) return right;
    if (stat_empty(right)) return left;

    Stat result;
    result.max_weight = std::max(left.max_weight, right.max_weight);
    result.earliest =
        (left.max_weight >= right.max_weight) ? left.earliest : right.earliest;
    result.total_length = left.total_length + right.total_length;
    result.min_cover = std::min(left.min_cover, right.min_cover);

    if (left.min_cover == result.min_cover)
        result.min_cover_length += left.min_cover_length;
    if (right.min_cover == result.min_cover)
        result.min_cover_length += right.min_cover_length;
    return result;
}

inline uint64_t stat_covered_length(const Stat& stat) noexcept {
    if (stat_empty(stat)) return 0;
    if (stat.min_cover == 0) return stat.total_length - stat.min_cover_length;
    return stat.total_length;
}

struct Block {
    ChunkArray<uint64_t> starts;
    ChunkArray<int64_t> weights;
    ChunkArray<int32_t> covers;
    ChunkArray<int32_t> start_counts;

    uint64_t tail_end = 0;
    int32_t start_sum = 0;
    Stat stat;

    Block() = default;
    explicit Block(uint32_t capacity)
        : starts(capacity),
          weights(capacity),
          covers(capacity),
          start_counts(capacity) {}

    Block(Block&&) noexcept = default;
    Block& operator=(Block&&) noexcept = default;
    ~Block() = default;
    Block(const Block&) = delete;
    Block& operator=(const Block&) = delete;

    uint32_t size() const noexcept { return starts.size(); }

    uint64_t first_key() const noexcept {
        return starts.size() == 0 ? tail_end : starts[0];
    }

    uint64_t gap_end(uint32_t index) const noexcept {
        return index + 1 < starts.size() ? starts[index + 1] : tail_end;
    }

    void append_gap(uint64_t start, int64_t weight, int32_t cover,
                    int32_t start_count, uint64_t end) {
        starts.push_back(start);
        weights.push_back(weight);
        covers.push_back(cover);
        start_counts.push_back(start_count);
        tail_end = end;
        start_sum += start_count;
    }

    void insert_gap(uint32_t position, uint64_t start, int64_t weight,
                    int32_t cover, int32_t start_count) {
        starts.insert(position, start);
        weights.insert(position, weight);
        covers.insert(position, cover);
        start_counts.insert(position, start_count);
        start_sum += start_count;
    }

    void add_raw_range(uint32_t begin, uint32_t end, int64_t weight_delta,
                       int32_t cover_delta) {
        for (uint32_t index = begin; index <= end; ++index) {
            weights[index] += weight_delta;
            covers[index] += cover_delta;
        }
    }

    void recompute() {
        Stat rebuilt;
        start_sum = 0;

        for (uint32_t index = 0; index < starts.size(); ++index) {
            const uint64_t start = starts[index];
            const uint64_t end = gap_end(index);
            const uint64_t length = end - start;

            rebuilt.total_length += length;
            if (weights[index] > rebuilt.max_weight) {
                rebuilt.max_weight = weights[index];
                rebuilt.earliest = start;
            }

            const int32_t cover = covers[index];
            if (cover < rebuilt.min_cover) {
                rebuilt.min_cover = cover;
                rebuilt.min_cover_length = length;
            } else if (cover == rebuilt.min_cover) {
                rebuilt.min_cover_length += length;
            }

            start_sum += start_counts[index];
        }

        stat = rebuilt;
    }
};

class IntervalAudit {
public:
    IntervalAudit() { blocks_.reserve(256); }

    explicit IntervalAudit(size_t expected_intervals) {
        if (expected_intervals != 0) {
            alive_bits_.assign((expected_intervals + 63) / 64, 0);
            blocks_.reserve((expected_intervals * 2) / BLOCK_TARGET + 16);
        } else {
            blocks_.reserve(256);
        }
    }

    uint64_t add(int64_t start, int64_t end, int64_t weight) {
        if (start > end) throw InvalidIntervalError("interval start is greater than end");

        const uint64_t id = static_cast<uint64_t>(records_.size());
        records_.push_back(IntervalInput{start, end, weight});
        ensure_alive_words(records_.size());
        set_alive(id, true);
        ++active_count_;

        if (start == end) return id;

        const uint64_t start_key = map_timestamp(start);
        const uint64_t end_key = map_timestamp(end);
        const int start_rank = ensure_coordinate(start_key);
        const int end_rank = ensure_coordinate(end_key);
        apply_gap_range(start_rank, end_rank, weight, 1, 1);
        return id;
    }

    void bulk_insert(std::vector<IntervalInput> intervals) {
        if (!records_.empty()) {
            for (const IntervalInput& interval : intervals)
                add(interval.start, interval.end, interval.weight);
            return;
        }

        for (const IntervalInput& interval : intervals) {
            if (interval.start > interval.end)
                throw InvalidIntervalError("interval start is greater than end");
        }

        records_.clear();
        records_.insert(records_.end(),
                        std::make_move_iterator(intervals.begin()),
                        std::make_move_iterator(intervals.end()));
        std::vector<IntervalInput>().swap(intervals);
        alive_bits_.assign((records_.size() + 63) / 64, ~0ULL);
        build_bulk();
        active_count_ = static_cast<uint64_t>(records_.size());
    }

    bool remove(uint64_t id) {
        if (id >= static_cast<uint64_t>(records_.size()) || !is_alive(id))
            return false;

        set_alive(id, false);
        --active_count_;

        const IntervalInput& interval = records_[static_cast<size_t>(id)];
        if (interval.start == interval.end) return true;

        const int start_rank = find_coordinate_rank(map_timestamp(interval.start));
        const int end_rank = find_coordinate_rank(map_timestamp(interval.end));
        if (start_rank < 0 || end_rank < 0 || start_rank >= end_rank)
            return false;

        apply_gap_range(start_rank, end_rank, -interval.weight, -1, -1);
        return true;
    }

    AuditResult query(int64_t query_start, int64_t query_end) {
        AuditResult result;
        result.peak_time = query_start;

        if (query_start >= query_end || blocks_.empty() || top_n_ == 0 ||
            top_[1].gap_count == 0) {
            return result;
        }

        const uint64_t query_left = map_timestamp(query_start);
        const uint64_t query_right = map_timestamp(query_end);
        const int left_position = last_gap_start_leq(query_left);
        const int right_position = last_gap_start_lt(query_right);
        if (left_position < 0 || right_position < 0 ||
            left_position > right_position || query_left >= global_max_) {
            return result;
        }

        const RankLocation left_location = block_at_gap_rank(left_position);
        const RankLocation right_location = block_at_gap_rank(right_position);
        Accumulator accumulator(query_left, query_right);
        int cover_at_left = 0;

        if (left_location.block == right_location.block) {
            prepare_block_raw(left_location.block);
            Block& block = blocks_[left_location.block];
            for (int local = left_location.local; local <= right_location.local; ++local) {
                accumulator.add_segment(block.starts[static_cast<uint32_t>(local)],
                                        block.gap_end(static_cast<uint32_t>(local)),
                                        block.weights[static_cast<uint32_t>(local)],
                                        block.covers[static_cast<uint32_t>(local)]);
            }
            cover_at_left = block.covers[static_cast<uint32_t>(left_location.local)];
        } else {
            prepare_block_raw(left_location.block);
            Block& left_block = blocks_[left_location.block];
            for (int local = left_location.local;
                 local < static_cast<int>(left_block.size()); ++local) {
                const uint32_t index = static_cast<uint32_t>(local);
                accumulator.add_segment(left_block.starts[index],
                                        left_block.gap_end(index),
                                        left_block.weights[index],
                                        left_block.covers[index]);
            }
            cover_at_left =
                left_block.covers[static_cast<uint32_t>(left_location.local)];

            prepare_block_raw(right_location.block);
            Block& right_block = blocks_[right_location.block];
            for (int local = 0; local <= right_location.local; ++local) {
                const uint32_t index = static_cast<uint32_t>(local);
                accumulator.add_segment(right_block.starts[index],
                                        right_block.gap_end(index),
                                        right_block.weights[index],
                                        right_block.covers[index]);
            }

            const Stat middle = range_query_top(
                1, 0, top_n_, left_location.block + 1, right_location.block);
            accumulator.add_stat(middle);
        }

        const int64_t start_prefix_right = prefix_start_count(right_position);
        const int64_t start_prefix_left = prefix_start_count(left_position);
        const int64_t ends_at_or_before_left =
            start_prefix_left - static_cast<int64_t>(cover_at_left);
        const int64_t overlap = start_prefix_right - ends_at_or_before_left;

        result.overlap_count = overlap > 0 ? overlap : 0;
        if (accumulator.has_peak()) {
            result.max_weight = accumulator.max_weight_value();
            result.peak_time = unmap_timestamp(accumulator.peak_key_value());
            result.covered_duration = accumulator.covered_length_value();
        }
        return result;
    }

    uint64_t active_count() const noexcept { return active_count_; }

    void reset() {
        records_.clear();
        alive_bits_.clear();
        blocks_.clear();
        block_first_.clear();
        top_.clear();
        top_n_ = 0;
        global_min_ = global_max_ = 0;
        active_count_ = 0;
    }

private:
#pragma pack(push, 1)
    struct Event {
        uint64_t key;
        uint32_t packed;
    };
#pragma pack(pop)

    struct RankLocation {
        int block;
        int local;
    };

    struct TopNode {
        Stat stat;
        int gap_count = 0;
        int start_sum = 0;
        int64_t lazy_weight = 0;
        int32_t lazy_cover = 0;
    };

    class Accumulator {
    public:
        Accumulator(uint64_t query_left, uint64_t query_right)
            : query_left_(query_left), query_right_(query_right) {}

        void add_segment(uint64_t start, uint64_t end, int64_t weight,
                         int32_t cover) {
            const uint64_t intersect_start = std::max(start, query_left_);
            const uint64_t intersect_end = std::min(end, query_right_);
            if (intersect_end <= intersect_start) return;

            has_peak_ = true;
            if (cover > 0) covered_length_ += intersect_end - intersect_start;

            if (weight > max_weight_ ||
                (weight == max_weight_ && intersect_start < peak_key_)) {
                max_weight_ = weight;
                peak_key_ = intersect_start;
            }
        }

        void add_stat(const Stat& stat) {
            if (stat_empty(stat)) return;
            covered_length_ += stat_covered_length(stat);
            if (!has_peak_ || stat.max_weight > max_weight_ ||
                (stat.max_weight == max_weight_ && stat.earliest < peak_key_)) {
                has_peak_ = true;
                max_weight_ = stat.max_weight;
                peak_key_ = stat.earliest;
            }
        }

        bool has_peak() const noexcept { return has_peak_; }
        int64_t max_weight_value() const noexcept { return max_weight_; }
        uint64_t peak_key_value() const noexcept { return peak_key_; }
        uint64_t covered_length_value() const noexcept { return covered_length_; }

    private:
        uint64_t query_left_;
        uint64_t query_right_;
        int64_t max_weight_ = std::numeric_limits<int64_t>::min();
        uint64_t peak_key_ = 0;
        uint64_t covered_length_ = 0;
        bool has_peak_ = false;
    };

    std::deque<IntervalInput> records_;
    std::vector<uint64_t> alive_bits_;
    std::vector<Block> blocks_;
    std::vector<uint64_t> block_first_;
    std::vector<TopNode> top_;
    std::vector<int> leaf_nodes_;

    int top_n_ = 0;
    uint64_t global_min_ = 0;
    uint64_t global_max_ = 0;
    uint64_t active_count_ = 0;

    void ensure_alive_words(size_t record_count) {
        const size_t words = (record_count + 63) / 64;
        if (alive_bits_.size() < words) alive_bits_.resize(words, 0);
    }

    bool is_alive(uint64_t id) const {
        return (alive_bits_[static_cast<size_t>(id >> 6)] >> (id & 63)) & 1ULL;
    }

    void set_alive(uint64_t id, bool value) {
        const size_t word = static_cast<size_t>(id >> 6);
        const uint64_t bit = 1ULL << (id & 63);
        if (value) alive_bits_[word] |= bit;
        else alive_bits_[word] &= ~bit;
    }

    void set_top_leaf(int node, int block_index) {
        TopNode& top = top_[node];
        const Block& block = blocks_[block_index];
        top.stat = block.stat;
        top.gap_count = static_cast<int>(block.size());
        top.start_sum = block.start_sum;
        top.lazy_weight = 0;
        top.lazy_cover = 0;
    }

    void pull_top(int node) {
        TopNode& top = top_[node];
        const TopNode& left = top_[node * 2];
        const TopNode& right = top_[node * 2 + 1];
        top.stat = combine_stats(left.stat, right.stat);
        top.gap_count = left.gap_count + right.gap_count;
        top.start_sum = left.start_sum + right.start_sum;
    }

    void build_top_recursive(int node, int left, int right) {
        if (right - left == 1) {
            set_top_leaf(node, left);
            leaf_nodes_[static_cast<size_t>(left)] = node;
            return;
        }
        const int middle = left + (right - left) / 2;
        build_top_recursive(node * 2, left, middle);
        build_top_recursive(node * 2 + 1, middle, right);
        pull_top(node);
    }

    void build_top() {
        top_n_ = static_cast<int>(blocks_.size());
        block_first_.resize(static_cast<size_t>(top_n_));
        leaf_nodes_.assign(static_cast<size_t>(top_n_), -1);
        for (int index = 0; index < top_n_; ++index)
            block_first_[index] = blocks_[index].first_key();

        top_.assign(static_cast<size_t>(4) * std::max(1, top_n_), TopNode{});
        if (top_n_ > 0) build_top_recursive(1, 0, top_n_);
    }

    void apply_top(int node, int64_t weight_delta, int32_t cover_delta) {
        TopNode& top = top_[node];
        top.stat.max_weight += weight_delta;
        top.stat.min_cover += cover_delta;
        top.lazy_weight += weight_delta;
        top.lazy_cover += cover_delta;
    }

    void push_top(int node) {
        TopNode& top = top_[node];
        if (top.lazy_weight == 0 && top.lazy_cover == 0) return;
        apply_top(node * 2, top.lazy_weight, top.lazy_cover);
        apply_top(node * 2 + 1, top.lazy_weight, top.lazy_cover);
        top.lazy_weight = 0;
        top.lazy_cover = 0;
    }

    void range_add_top(int node, int left, int right, int query_left,
                      int query_right, int64_t weight_delta,
                      int32_t cover_delta) {
        if (query_right <= left || right <= query_left) return;
        if (query_left <= left && right <= query_right) {
            apply_top(node, weight_delta, cover_delta);
            return;
        }
        push_top(node);
        const int middle = left + (right - left) / 2;
        range_add_top(node * 2, left, middle, query_left, query_right,
                      weight_delta, cover_delta);
        range_add_top(node * 2 + 1, middle, right, query_left, query_right,
                      weight_delta, cover_delta);
        pull_top(node);
    }

    Stat range_query_top(int node, int left, int right, int query_left,
                         int query_right) {
        if (query_right <= left || right <= query_left) return Stat{};
        if (query_left <= left && right <= query_right)
            return top_[node].stat;

        push_top(node);
        const int middle = left + (right - left) / 2;
        const Stat left_stat =
            range_query_top(node * 2, left, middle, query_left, query_right);
        const Stat right_stat =
            range_query_top(node * 2 + 1, middle, right, query_left, query_right);
        return combine_stats(left_stat, right_stat);
    }

    void point_refresh_top(int node, int left, int right, int block_index) {
        if (right - left == 1) {
            set_top_leaf(node, block_index);
            return;
        }
        push_top(node);
        const int middle = left + (right - left) / 2;
        if (block_index < middle)
            point_refresh_top(node * 2, left, middle, block_index);
        else
            point_refresh_top(node * 2 + 1, middle, right, block_index);
        pull_top(node);
    }

    void refresh_block_leaf(int block_index) {
        const int leaf = leaf_nodes_[static_cast<size_t>(block_index)];
        set_top_leaf(leaf, block_index);
        for (int node = leaf / 2; node != 0; node /= 2)
            pull_top(node);
    }

    void push_block_path(int node, int left, int right, int block_index) {
        if (right - left == 1) return;
        push_top(node);
        const int middle = left + (right - left) / 2;
        if (block_index < middle)
            push_block_path(node * 2, left, middle, block_index);
        else
            push_block_path(node * 2 + 1, middle, right, block_index);
    }

    void modify_block_range(int block_index, uint32_t begin, uint32_t end,
                            int64_t weight_delta, int32_t cover_delta,
                            int32_t start_count_delta) {
        push_block_path(1, 0, top_n_, block_index);
        const int leaf_node = leaf_nodes_[static_cast<size_t>(block_index)];
        TopNode& leaf = top_[static_cast<size_t>(leaf_node)];
        Block& block = blocks_[static_cast<size_t>(block_index)];
        const int64_t pending_weight = leaf.lazy_weight;
        const int32_t pending_cover = leaf.lazy_cover;

        if (start_count_delta != 0) {
            block.start_counts[begin] += start_count_delta;
            block.start_sum += start_count_delta;
        }

        Stat rebuilt;
        for (uint32_t index = 0; index < block.size(); ++index) {
            int64_t weight = block.weights[index] + pending_weight;
            int32_t cover = block.covers[index] + pending_cover;
            if (index >= begin && index <= end) {
                weight += weight_delta;
                cover += cover_delta;
            }
            block.weights[index] = weight;
            block.covers[index] = cover;

            const uint64_t start = block.starts[index];
            const uint64_t length = block.gap_end(index) - start;
            rebuilt.total_length += length;
            if (weight > rebuilt.max_weight) {
                rebuilt.max_weight = weight;
                rebuilt.earliest = start;
            }
            if (cover < rebuilt.min_cover) {
                rebuilt.min_cover = cover;
                rebuilt.min_cover_length = length;
            } else if (cover == rebuilt.min_cover) {
                rebuilt.min_cover_length += length;
            }
        }

        block.stat = rebuilt;
        leaf.lazy_weight = 0;
        leaf.lazy_cover = 0;
        refresh_block_leaf(block_index);
    }

    void prepare_block_raw_recursive(int node, int left, int right,
                                     int block_index) {
        if (right - left == 1) {
            TopNode& top = top_[node];
            Block& block = blocks_[block_index];
            if (top.lazy_weight != 0 || top.lazy_cover != 0) {
                for (uint32_t index = 0; index < block.size(); ++index) {
                    block.weights[index] += top.lazy_weight;
                    block.covers[index] += top.lazy_cover;
                }
                block.stat = top.stat;
                top.lazy_weight = 0;
                top.lazy_cover = 0;
            }
            return;
        }
        push_top(node);
        const int middle = left + (right - left) / 2;
        if (block_index < middle)
            prepare_block_raw_recursive(node * 2, left, middle, block_index);
        else
            prepare_block_raw_recursive(node * 2 + 1, middle, right,
                                        block_index);
    }

    void prepare_block_raw(int block_index) {
        prepare_block_raw_recursive(1, 0, top_n_, block_index);
    }

    RankLocation block_at_gap_rank(int rank) const {
        int node = 1;
        int left = 0;
        int right = top_n_;
        while (right - left > 1) {
            const int middle = left + (right - left) / 2;
            const int left_node = node * 2;
            const int left_gaps = top_[left_node].gap_count;
            if (rank < left_gaps) {
                node = left_node;
                right = middle;
            } else {
                rank -= left_gaps;
                node = left_node + 1;
                left = middle;
            }
        }
        return {left, rank};
    }

    int gap_offset_before_block(int block_index) const {
        int node = 1;
        int left = 0;
        int right = top_n_;
        int offset = 0;
        while (right - left > 1) {
            const int middle = left + (right - left) / 2;
            const int left_node = node * 2;
            if (block_index < middle) {
                node = left_node;
                right = middle;
            } else {
                offset += top_[left_node].gap_count;
                node = left_node + 1;
                left = middle;
            }
        }
        return offset;
    }

    int prefix_start_count(int rank) const {
        int node = 1;
        int left = 0;
        int right = top_n_;
        int remaining = rank;
        int result = 0;

        while (right - left > 1) {
            const int middle = left + (right - left) / 2;
            const int left_node = node * 2;
            const int left_gaps = top_[left_node].gap_count;
            if (remaining < left_gaps) {
                node = left_node;
                right = middle;
                continue;
            }
            remaining -= left_gaps;
            result += top_[left_node].start_sum;
            node = left_node + 1;
            left = middle;
        }

        const Block& block = blocks_[static_cast<size_t>(left)];
        for (int local = 0; local <= remaining; ++local)
            result += block.start_counts[static_cast<uint32_t>(local)];
        return result;
    }

    int find_block_for_key_leq(uint64_t key) const {
        const auto begin = block_first_.begin();
        const auto end = block_first_.end();
        const auto found = std::upper_bound(begin, end, key);
        if (found == begin) return 0;
        return static_cast<int>(found - begin) - 1;
    }

    int find_coordinate_rank(uint64_t key) const {
        if (blocks_.empty()) return -1;
        const int block_index = find_block_for_key_leq(key);
        const Block& block = blocks_[static_cast<size_t>(block_index)];
        const uint64_t* begin = block.starts.data();
        const uint64_t* end = begin + block.size();
        const uint64_t* found = std::lower_bound(begin, end, key);
        if (found != end && *found == key) {
            return gap_offset_before_block(block_index) +
                   static_cast<int>(found - begin);
        }
        if (key == global_max_) return top_[1].gap_count;
        return -1;
    }

    int last_gap_start_leq(uint64_t key) const {
        const int block_index = find_block_for_key_leq(key);
        const Block& block = blocks_[static_cast<size_t>(block_index)];
        const uint64_t* begin = block.starts.data();
        const uint64_t* end = begin + block.size();
        const uint64_t* found = std::upper_bound(begin, end, key);
        if (found == begin) return -1;
        const int local = static_cast<int>(found - begin) - 1;
        return gap_offset_before_block(block_index) + local;
    }

    int last_gap_start_lt(uint64_t key) const {
        const int block_index = find_block_for_key_leq(key);
        const Block& block = blocks_[static_cast<size_t>(block_index)];
        const uint64_t* begin = block.starts.data();
        const uint64_t* end = begin + block.size();
        const uint64_t* found = std::lower_bound(begin, end, key);
        const int local = static_cast<int>(found - begin) - 1;
        return gap_offset_before_block(block_index) + local;
    }

    void apply_gap_range(int start_rank, int end_rank, int64_t weight_delta,
                         int32_t cover_delta, int32_t start_count_delta) {
        if (start_rank < 0 || end_rank <= start_rank) return;

        const RankLocation left = block_at_gap_rank(start_rank);
        const RankLocation right = block_at_gap_rank(end_rank - 1);
        if (left.block < 0 || right.block < 0) return;

        if (left.block == right.block) {
            modify_block_range(
                left.block, static_cast<uint32_t>(left.local),
                static_cast<uint32_t>(right.local), weight_delta, cover_delta,
                start_count_delta);
            return;
        }

        Block& left_block = blocks_[static_cast<size_t>(left.block)];
        modify_block_range(
            left.block, static_cast<uint32_t>(left.local),
            left_block.size() - 1, weight_delta, cover_delta,
            start_count_delta);

        modify_block_range(
            right.block, 0, static_cast<uint32_t>(right.local),
            weight_delta, cover_delta, 0);

        if (left.block + 1 < right.block) {
            range_add_top(1, 0, top_n_, left.block + 1, right.block,
                           weight_delta, cover_delta);
        }
    }

    int ensure_coordinate(uint64_t key) {
        const int existing = find_coordinate_rank(key);
        if (existing >= 0) return existing;

        if (blocks_.empty()) {
            Block block(0);
            block.tail_end = key;
            blocks_.push_back(std::move(block));
            build_top();
            global_min_ = global_max_ = key;
            return 0;
        }

        const int block_index = find_block_for_key_leq(key);
        prepare_block_raw(block_index);
        Block& block = blocks_[static_cast<size_t>(block_index)];

        if (block.size() == 0) {
            if (key < block.tail_end) {
                block.append_gap(key, 0, 0, 0, block.tail_end);
                global_min_ = key;
            } else {
                const uint64_t old_max = block.tail_end;
                block.append_gap(old_max, 0, 0, 0, key);
                block.tail_end = key;
                global_max_ = key;
            }
            block.recompute();
            block_first_[static_cast<size_t>(block_index)] = block.first_key();
            refresh_block_leaf(block_index);
            return find_coordinate_rank(key);
        }

        if (key < block.first_key()) {
            block.insert_gap(0, key, 0, 0, 0);
            block.recompute();
            block_first_[static_cast<size_t>(block_index)] = key;
            global_min_ = key;
            refresh_block_leaf(block_index);
            return find_coordinate_rank(key);
        }

        if (key > global_max_) {
            const int last_index = static_cast<int>(blocks_.size()) - 1;
            prepare_block_raw(last_index);
            Block& last_block = blocks_[static_cast<size_t>(last_index)];
            const uint64_t old_max = global_max_;
            last_block.append_gap(old_max, 0, 0, 0, key);
            global_max_ = key;
            last_block.recompute();
            block_first_[static_cast<size_t>(last_index)] =
                last_block.first_key();
            refresh_block_leaf(last_index);
            return find_coordinate_rank(key);
        }

        const uint64_t* begin = block.starts.data();
        const uint64_t* end = begin + block.size();
        const uint64_t* upper = std::upper_bound(begin, end, key);
        const uint32_t split_local =
            static_cast<uint32_t>(upper - begin) - 1;
        const int64_t inherited_weight = block.weights[split_local];
        const int32_t inherited_cover = block.covers[split_local];

        block.insert_gap(split_local + 1, key, inherited_weight,
                         inherited_cover, 0);
        block.recompute();

        if (block.size() >= BLOCK_SPLIT_AT) {
            split_block(block_index);
        } else {
            block_first_[static_cast<size_t>(block_index)] = block.first_key();
            refresh_block_leaf(block_index);
        }
        return find_coordinate_rank(key);
    }

    void split_block(int source_index) {
        Block& source = blocks_[static_cast<size_t>(source_index)];
        const uint32_t middle = source.size() / 2;
        const uint64_t new_first_key = source.starts[middle];
        const uint64_t new_tail_end = source.tail_end;
        const uint32_t suffix_size = source.size() - middle;

        Block destination(suffix_size);
        for (uint32_t index = middle; index < source.size(); ++index) {
            destination.append_gap(source.starts[index],
                                   source.weights[index],
                                   source.covers[index],
                                   source.start_counts[index],
                                   new_tail_end);
        }
        destination.recompute();

        source.starts.truncate(middle);
        source.weights.truncate(middle);
        source.covers.truncate(middle);
        source.start_counts.truncate(middle);
        source.tail_end = new_first_key;
        source.recompute();

        blocks_.insert(blocks_.begin() + source_index + 1,
                       std::move(destination));
        build_top();
    }

    void build_bulk() {
        const size_t interval_count = records_.size();
        if (interval_count == 0) return;

        std::vector<Event> events;
        events.reserve(2 * interval_count);
        for (uint32_t index = 0; index < interval_count; ++index) {
            const IntervalInput& interval = records_[index];
            if (interval.start == interval.end) continue;
            const uint32_t record_bits = index << 1;
            events.push_back(Event{map_timestamp(interval.start),
                                   record_bits | 1U});
            events.push_back(Event{map_timestamp(interval.end), record_bits});
        }

        if (events.empty()) {
            build_top();
            return;
        }

        std::sort(events.begin(), events.end(),
                  [](const Event& left, const Event& right) {
                      return left.key < right.key;
                  });

        Block current(BLOCK_TARGET);
        int64_t current_weight = 0;
        int32_t current_cover = 0;
        size_t index = 0;
        global_min_ = events.front().key;

        while (index < events.size()) {
            const uint64_t coordinate = events[index].key;
            size_t next = index;
            int32_t start_count = 0;

            while (next < events.size() && events[next].key == coordinate) {
                const Event& event = events[next];
                const uint32_t record_index = event.packed >> 1;
                const bool is_start = (event.packed & 1U) != 0;
                const IntervalInput& interval = records_[record_index];
                if (is_start) {
                    current_weight += interval.weight;
                    ++current_cover;
                    ++start_count;
                } else {
                    current_weight -= interval.weight;
                    --current_cover;
                }
                ++next;
            }

            if (next < events.size()) {
                const uint64_t next_coordinate = events[next].key;
                if (current.size() == BLOCK_TARGET) {
                    current.recompute();
                    blocks_.push_back(std::move(current));
                    current = Block(BLOCK_TARGET);
                }
                current.append_gap(coordinate, current_weight, current_cover,
                                   start_count, next_coordinate);
            }
            index = next;
        }

        if (current.size() != 0) {
            current.recompute();
            blocks_.push_back(std::move(current));
        }
        global_max_ = events.back().key;

        std::vector<Event>().swap(events);
        build_top();
    }
};

} // namespace interval_audit
