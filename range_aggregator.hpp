// SPDX-License-Identifier: MIT
//
// ragg::RangeAggregateIndex<Dim> / ragg::RangeAggregator
//
// Embeddable dynamic orthogonal range-aggregate index for 1..4 dimensional
// points with double-precision weights. Supports:
//   - bulk loading an initial point set,
//   - point insert / delete / weight assignment / weight delta,
//   - axis-aligned closed-hyper-rectangle queries returning exact
//     count, weight sum (double-double precision), min and max weight.
//
// Correctness properties:
//   * count / min / max are always recomputed from the current active set on
//     every mutation (no incremental extrema cache that can retain deleted
//     records);
//   * coincident coordinates are distinct records keyed by (coordinate, rid)
//     tie breaking, so independent insert/delete of duplicate points is exact;
//   * the sum is carried as a normalized double-double (about 106 significant
//     bits) and tree aggregates are rebuilt by merging child aggregates of the
//     *current* weights, so hundreds of thousands of +/- large add/delete/
//     modify operations cannot accumulate scalar drift;
//   * empty boxes and inverted bounds yield an empty aggregate; non-finite
//     coordinates/weights/bounds and illegal dimensions are reported via
//     Status / RaggError instead of producing undefined results.
//
// The structure is a weight-balanced (scapegoat-style) KD-tree with exact
// subtree bounding boxes and cached aggregates. Deleted records become
// tombstones whose aggregates are neutral; imbalanced subtrees produced by
// adversarial insertion order are locally median-rebuilt.

#ifndef RAGG_RANGE_AGGREGATOR_HPP
#define RAGG_RANGE_AGGREGATOR_HPP

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace ragg {

constexpr int kMaxDimension = 4;
constexpr int kMinDimension = 1;
constexpr std::uint32_t kNone = UINT32_MAX;

enum class Status : int {
    Ok = 0,
    InvalidDimension = 1,
    NonFiniteCoordinate = 2,
    NonFiniteWeight = 3,
    NonFiniteBounds = 4,
    DuplicateId = 5,
    UnknownId = 6,
    InvalidOperation = 7,
    RecordLimit = 8
};

inline const char* statusName(Status status) noexcept {
    switch (status) {
        case Status::Ok: return "Ok";
        case Status::InvalidDimension: return "InvalidDimension";
        case Status::NonFiniteCoordinate: return "NonFiniteCoordinate";
        case Status::NonFiniteWeight: return "NonFiniteWeight";
        case Status::NonFiniteBounds: return "NonFiniteBounds";
        case Status::DuplicateId: return "DuplicateId";
        case Status::UnknownId: return "UnknownId";
        case Status::InvalidOperation: return "InvalidOperation";
        case Status::RecordLimit: return "RecordLimit";
    }
    return "UnknownStatus";
}

class RaggError : public std::invalid_argument {
public:
    RaggError(Status status, const std::string& message)
        : std::invalid_argument(message), status_(status) {}
    Status status() const noexcept { return status_; }
private:
    Status status_;
};

inline void checkStatus(Status status) {
    if (status != Status::Ok) {
        throw RaggError(status, std::string("ragg: ") + statusName(status));
    }
}

// Result of a range query. For an empty range count == 0, sum == 0 and
// min_weight/max_weight are +/- infinity (use `empty()`).
struct Aggregate {
    std::uint64_t count = 0;
    double sum = 0.0;
    double min_weight = std::numeric_limits<double>::infinity();
    double max_weight = -std::numeric_limits<double>::infinity();

    bool empty() const noexcept { return count == 0; }
};

namespace detail {

// Normalized double-double: value == (double)(hi + lo) with hi the leading
// double and lo the residual. ~106 bits of mantissa.
struct DD {
    double hi = 0.0;
    double lo = 0.0;
};

inline DD ddFromDouble(double x) noexcept { return DD{x, 0.0}; }

// Knuth's two-sum: returns s = fl(a+b) and e = a+b-s exactly (as doubles).
inline void twoSum(double a, double b, double& s, double& e) noexcept {
    s = a + b;
    double aPrime = s - b;
    double bPrime = s - aPrime;
    e = (a - aPrime) + (b - bPrime);
}

// Add two double-doubles using the Dekker/Knuth sequence.
inline DD ddAdd(const DD& a, const DD& b) noexcept {
    double s, e;
    twoSum(a.hi, b.hi, s, e);
    e += a.lo;
    e += b.lo;
    double hi = s + e;
    double lo = e - (hi - s);
    return DD{hi, lo};
}

inline DD ddAddDouble(const DD& a, double x) noexcept {
    return ddAdd(a, DD{x, 0.0});
}

inline double ddToDouble(const DD& v) noexcept {
    return v.hi + v.lo;
}

inline bool allFinite(const double* values, int dim) noexcept {
    for (int i = 0; i < dim; ++i) {
        if (!std::isfinite(values[i])) return false;
    }
    return true;
}

// Deterministic pseudo-random tie breaker for records sharing an exact
// coordinate on a split axis. Derived from the stable internal record id so
// builds, routing and subtree rebuilds agree on one total order and monotonic
// insertion order cannot form a chain on fully coincident points.
inline std::uint64_t ridTie(std::uint32_t rid) noexcept {
    std::uint64_t x = static_cast<std::uint64_t>(rid) + 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

// Exact sum of a sequence of binary64 values via per-exponent signed
// 53-bit significand accumulators in __int128. Used by the test/benchmark
// oracle to establish the precision ground truth.
class ExactSumAccumulator {
public:
    static constexpr int kMinK = -1074;
    static constexpr int kMaxK = 971;
    static constexpr int kSlots = kMaxK - kMinK + 1; // 2046

    ExactSumAccumulator() { clear(); }

    void clear() {
        for (auto& bin : bins_) bin = 0;
    }

    void add(double x) noexcept {
        std::uint64_t bits;
        std::memcpy(&bits, &x, sizeof(bits));
        const int sign = static_cast<int>(bits >> 63);
        const int biased = static_cast<int>((bits >> 52) & 0x7ffULL);
        const std::uint64_t frac = bits & ((1ULL << 52) - 1);
        int k;
        __int128 mantissa;
        if (biased == 0) {
            if (frac == 0) return; // +/-0
            mantissa = static_cast<__int128>(frac);
            k = -1074; // subnormal: value = sign * frac * 2^-1074
        } else {
            mantissa = static_cast<__int128>(frac | (1ULL << 52));
            k = biased - 1023 - 52;
        }
        const int idx = k - kMinK;
        bins_[idx] += sign ? -mantissa : mantissa;
    }

    // Approximate the exact sum as long double (on platforms where long
    // double is 80/128-bit this is high precision; on arm64 macOS it is
    // binary64, so callers should only use it as an independent cross-check).
    long double toLongDouble() const noexcept {
        int top = -1;
        for (int i = kSlots - 1; i >= 0; --i) {
            if (bins_[i] != 0) { top = i; break; }
        }
        if (top < 0) return 0.0L;
        const int kTop = top + kMinK;
        long double result = 0.0L;
        for (int i = top; i >= 0; --i) {
            if (bins_[i] == 0) continue;
            const int k = i + kMinK;
            long double term = static_cast<long double>(bins_[i]);
            term *= std::ldexpl(1.0L, k - kTop);
            result += term;
        }
        return result * std::ldexpl(1.0L, kTop);
    }

    // Returns the exact sum rounded to double (correctly rounded-ish via
    // long double assembly followed by a double cast).
    double toDouble() const noexcept {
        return static_cast<double>(toLongDouble());
    }

private:
    __int128 bins_[kSlots];
};

// Compact open-addressing id -> record-id map with linear probing and
// backward-shift deletion (no tombstones). Load factor stays <= 0.7.
class FlatIdMap {
public:
    explicit FlatIdMap(std::size_t expected = 0) {
        reserve(expected == 0 ? 64 : expected);
    }

    std::size_t size() const noexcept { return size_; }
    std::size_t capacity() const noexcept { return keys_.size(); }

    void reserve(std::size_t expected_live) {
        std::size_t cap = 16;
        while (cap < expected_live * 10 / 7 + 16) cap <<= 1;
        if (cap <= keys_.size()) return;
        rehash(cap);
    }

    bool insert(std::uint64_t key, std::uint32_t value) {
        if (size_ + 1 > keys_.size() * 7 / 10) rehash(keys_.size() * 2);
        const std::size_t mask = keys_.size() - 1;
        std::size_t i = hashKey(key) & mask;
        while (used_[i]) {
            if (keys_[i] == key) return false;
            i = (i + 1) & mask;
        }
        used_[i] = 1;
        keys_[i] = key;
        values_[i] = value;
        ++size_;
        return true;
    }

    bool contains(std::uint64_t key) const {
        bool found = false;
        (void)get(key, found);
        return found;
    }

    std::uint32_t get(std::uint64_t key, bool& found) const {
        const std::size_t mask = keys_.size() - 1;
        std::size_t i = hashKey(key) & mask;
        while (used_[i]) {
            if (keys_[i] == key) {
                found = true;
                return values_[i];
            }
            i = (i + 1) & mask;
        }
        found = false;
        return 0;
    }

    bool erase(std::uint64_t key) {
        const std::size_t m = keys_.size();
        const std::size_t mask = m - 1;
        std::size_t i = hashKey(key) & mask;
        while (used_[i]) {
            if (keys_[i] == key) {
                removeAt(i);
                return true;
            }
            i = (i + 1) & mask;
        }
        return false;
    }

    void clear() {
        std::fill(used_.begin(), used_.end(), static_cast<std::uint8_t>(0));
        size_ = 0;
    }

private:
    static std::uint64_t hashKey(std::uint64_t x) noexcept {
        x ^= x >> 30;
        x *= 0xbf58476d1ce4e5b9ULL;
        x ^= x >> 27;
        x *= 0x94d049bb133111ebULL;
        x ^= x >> 31;
        return x;
    }

    void rehash(std::size_t new_cap) {
        std::vector<std::uint64_t> old_keys;
        std::vector<std::uint32_t> old_values;
        std::vector<std::uint8_t> old_used;
        old_keys.swap(keys_);
        old_values.swap(values_);
        old_used.swap(used_);
        keys_.assign(new_cap, 0);
        values_.assign(new_cap, 0);
        used_.assign(new_cap, 0);
        size_ = 0;
        for (std::size_t i = 0; i < old_used.size(); ++i) {
            if (old_used[i]) insert(old_keys[i], old_values[i]);
        }
    }

    // Backward-shift deletion for linear-probing hash tables.
    void removeAt(std::size_t i) {
        const std::size_t m = keys_.size();
        keys_[i] = 0;
        used_[i] = 0;
        --size_;
        std::size_t j = (i + 1) % m;
        while (used_[j]) {
            const std::uint64_t k = keys_[j];
            const std::size_t h = hashKey(k) % m;
            const bool shift =
                (j > i && (h <= i || h > j)) ||
                (j < i && (h <= i && h > j));
            if (shift) {
                keys_[i] = k;
                values_[i] = values_[j];
                used_[i] = 1;
                keys_[j] = 0;
                used_[j] = 0;
                i = j;
            }
            j = (j + 1) % m;
        }
    }

    std::vector<std::uint64_t> keys_;
    std::vector<std::uint32_t> values_;
    std::vector<std::uint8_t> used_;
    std::size_t size_ = 0;
};

} // namespace detail

// Fast compile-time-dimension engine. Dim is 1..4; the benchmark hot path
// uses RangeAggregateIndex<4>.
template <int Dim>
class RangeAggregateIndex {
    static_assert(Dim >= 1 && Dim <= kMaxDimension, "Dim must be in [1,4]");

    struct Point {
        std::array<double, Dim> coord{};
        double weight = 0.0;
    };

    struct Node {
        std::array<double, Dim> lo{};
        std::array<double, Dim> hi{};
        detail::DD sum;
        double min_weight = std::numeric_limits<double>::infinity();
        double max_weight = -std::numeric_limits<double>::infinity();
        std::uint32_t count = 0; // active points in subtree (<= record count)
        std::uint32_t rid = kNone;
        std::uint32_t left = kNone;
        std::uint32_t right = kNone;
        std::uint32_t parent = kNone;
        // Low 24 bits: structural subtree size (spec scale << 2^24).
        // High 8 bits: split axis. Packed to keep Node at 120 bytes.
        std::uint32_t size_and_axis = 0;

        int axis() const noexcept { return static_cast<int>(size_and_axis >> 24); }
        void setAxis(int axis) noexcept {
            size_and_axis = (size_and_axis & 0x00ffffffu) |
                            (static_cast<std::uint32_t>(axis) << 24);
        }
        std::uint32_t subtreeSize() const noexcept {
            return size_and_axis & 0x00ffffffu;
        }
        void setSubtreeSize(std::uint32_t size) noexcept {
            size_and_axis = (size_and_axis & 0xff000000u) | (size & 0x00ffffffu);
        }
    };

public:
    explicit RangeAggregateIndex(std::size_t expected_records = 0)
        : id_map_(expected_records) {
        if (expected_records > 0) {
            points_.reserve(expected_records);
            alive_.reserve(expected_records);
            tie_.reserve(expected_records);
            node_of_.reserve(expected_records);
            nodes_.reserve(expected_records);
        }
    }

    Status bulkLoad(const std::uint64_t* ids, const double* coords_row_major,
                    const double* weights, std::size_t n) {
        if (ids == nullptr || coords_row_major == nullptr || weights == nullptr) {
            return Status::InvalidOperation;
        }
        for (std::size_t i = 0; i < n; ++i) {
            if (!detail::allFinite(coords_row_major + i * Dim, Dim)) {
                return Status::NonFiniteCoordinate;
            }
            if (!std::isfinite(weights[i])) return Status::NonFiniteWeight;
            if (id_map_.contains(ids[i])) return Status::DuplicateId;
        }
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint32_t rid = static_cast<std::uint32_t>(points_.size());
            if (rid == kNone) return Status::RecordLimit;
            Point p;
            for (int d = 0; d < Dim; ++d) p.coord[d] = coords_row_major[i * Dim + d];
            p.weight = weights[i];
            points_.push_back(p);
            alive_.push_back(1);
            tie_.push_back(detail::ridTie(rid));
            node_of_.push_back(kNone);
            id_map_.insert(ids[i], rid);
            ++live_count_;
        }
        rebuildAll();
        return Status::Ok;
    }

    Status bulkLoad(const std::vector<std::uint64_t>& ids,
                    const std::vector<std::array<double, Dim>>& coords,
                    const std::vector<double>& weights) {
        if (ids.size() != coords.size() || ids.size() != weights.size()) {
            return Status::InvalidOperation;
        }
        std::vector<double> flat;
        flat.reserve(coords.size() * Dim);
        for (const auto& c : coords) {
            for (int d = 0; d < Dim; ++d) flat.push_back(c[d]);
        }
        return bulkLoad(ids.data(), flat.data(), weights.data(), ids.size());
    }

    Status insert(std::uint64_t id, const double* coords, double weight) {
        if (coords == nullptr) return Status::InvalidOperation;
        if (!detail::allFinite(coords, Dim)) return Status::NonFiniteCoordinate;
        if (!std::isfinite(weight)) return Status::NonFiniteWeight;
        if (id_map_.contains(id)) return Status::DuplicateId;
        const std::uint32_t rid = static_cast<std::uint32_t>(points_.size());
        if (rid == kNone) return Status::RecordLimit;

        Point p;
        for (int d = 0; d < Dim; ++d) p.coord[d] = coords[d];
        p.weight = weight;
        points_.push_back(p);
        alive_.push_back(1);
        tie_.push_back(detail::ridTie(rid));
        node_of_.push_back(kNone);
        id_map_.insert(id, rid);
        ++live_count_;

        if (root_ == kNone) {
            const std::uint32_t ni = allocNode();
            initLeaf(ni, rid, 0, kNone);
            root_ = ni;
            return Status::Ok;
        }

        path_.clear();
        std::uint32_t cur = root_;
        while (true) {
            path_.push_back(cur);
            const Node& node = nodes_[cur];
            const int axis = node.axis();
            const bool go_left = keyLess(rid, node.rid, axis);
            const std::uint32_t next = go_left ? node.left : node.right;
            if (next == kNone) {
                const std::uint32_t ni = allocNode();
                initLeaf(ni, rid, (axis + 1) % Dim, cur);
                if (go_left) nodes_[cur].left = ni;
                else nodes_[cur].right = ni;
                recomputePath(cur);
                rebalanceAlongPath();
                return Status::Ok;
            }
            cur = next;
        }
    }

    Status insert(std::uint64_t id, const std::array<double, Dim>& coord, double weight) {
        return insert(id, coord.data(), weight);
    }

    Status erase(std::uint64_t id) {
        bool found = false;
        const std::uint32_t rid = id_map_.get(id, found);
        if (!found) return Status::UnknownId;
        id_map_.erase(id);
        alive_[rid] = 0;
        --live_count_;
        recomputePath(node_of_[rid]);
        return Status::Ok;
    }

    Status setWeight(std::uint64_t id, double weight) {
        if (!std::isfinite(weight)) return Status::NonFiniteWeight;
        bool found = false;
        const std::uint32_t rid = id_map_.get(id, found);
        if (!found) return Status::UnknownId;
        points_[rid].weight = weight;
        recomputePath(node_of_[rid]);
        return Status::Ok;
    }

    Status addWeight(std::uint64_t id, double delta) {
        if (!std::isfinite(delta)) return Status::NonFiniteWeight;
        bool found = false;
        const std::uint32_t rid = id_map_.get(id, found);
        if (!found) return Status::UnknownId;
        const double next = points_[rid].weight + delta;
        if (!std::isfinite(next)) return Status::NonFiniteWeight;
        points_[rid].weight = next;
        recomputePath(node_of_[rid]);
        return Status::Ok;
    }

    // Single-traversal precise range query. Throws RaggError on non-finite
    // bounds; an inverted box is treated as an empty range.
    Aggregate query(const double* low, const double* high) const {
        validateBounds(low, high);
        Aggregate out;
        detail::DD sum_acc{0.0, 0.0};
        if (root_ == kNone) return out;
        for (int d = 0; d < Dim; ++d) {
            if (low[d] > high[d]) return out;
        }
        traverseQuery(low, high,
                      [&](const Node* covered) {
                          out.count += covered->count;
                          sum_acc = detail::ddAdd(sum_acc, covered->sum);
                          out.min_weight =
                              std::min(out.min_weight, covered->min_weight);
                          out.max_weight =
                              std::max(out.max_weight, covered->max_weight);
                      },
                      [&](const Point& p) {
                          out.count += 1;
                          sum_acc = detail::ddAddDouble(sum_acc, p.weight);
                          out.min_weight = std::min(out.min_weight, p.weight);
                          out.max_weight = std::max(out.max_weight, p.weight);
                      });
        out.sum = detail::ddToDouble(sum_acc);
        return out;
    }

    std::uint64_t size() const noexcept { return live_count_; }
    std::size_t nodeCount() const noexcept { return nodes_.size(); }
    std::size_t recordCount() const noexcept { return points_.size(); }
    int treeHeight() const noexcept { return heightRec(root_); }

    void reserve(std::size_t expected_live) {
        id_map_.reserve(expected_live);
        points_.reserve(expected_live);
        alive_.reserve(expected_live);
        tie_.reserve(expected_live);
        node_of_.reserve(expected_live);
        nodes_.reserve(expected_live);
    }

    void clear() {
        points_.clear();
        alive_.clear();
        tie_.clear();
        node_of_.clear();
        nodes_.clear();
        free_nodes_.clear();
        id_map_.clear();
        root_ = kNone;
        live_count_ = 0;
        path_.clear();
        scratch_rids_.clear();
        scratch_idxs_.clear();
    }

private:
    static constexpr std::size_t kStackCapacity = 160;

    void validateBounds(const double* low, const double* high) const {
        if (low == nullptr || high == nullptr) {
            throw RaggError(Status::InvalidOperation, "ragg: null query bounds");
        }
        for (int d = 0; d < Dim; ++d) {
            if (!std::isfinite(low[d]) || !std::isfinite(high[d])) {
                throw RaggError(Status::NonFiniteBounds, "ragg: non-finite query bound");
            }
        }
    }

    static bool pointInBox(const std::array<double, Dim>& c,
                           const double* low, const double* high) noexcept {
        for (int d = 0; d < Dim; ++d) {
            if (c[d] < low[d] || c[d] > high[d]) return false;
        }
        return true;
    }

    template <class OnCovered, class OnPoint>
    void traverseQuery(const double* low, const double* high,
                       OnCovered on_covered, OnPoint on_point) const {
        validateBounds(low, high);
        if (root_ == kNone) return;
        for (int d = 0; d < Dim; ++d) {
            if (low[d] > high[d]) return;
        }

        std::uint32_t fixed_stack[kStackCapacity];
        std::size_t top = 0;
        fixed_stack[top++] = root_;
        std::vector<std::uint32_t> heap_stack;

        auto push_node = [&](std::uint32_t node) {
            if (top < kStackCapacity) {
                fixed_stack[top++] = node;
            } else {
                if (heap_stack.empty()) {
                    heap_stack.reserve(128);
                    for (std::size_t i = 0; i < top; ++i) heap_stack.push_back(fixed_stack[i]);
                }
                heap_stack.push_back(node);
            }
        };

        while (top > 0 || !heap_stack.empty()) {
            std::uint32_t ni;
            if (!heap_stack.empty()) {
                ni = heap_stack.back();
                heap_stack.pop_back();
            } else {
                ni = fixed_stack[--top];
            }
            const Node& node = nodes_[ni];
            if (node.count == 0) continue;

            bool disjoint = false;
            bool fully_covered = true;
            for (int d = 0; d < Dim; ++d) {
                if (node.hi[d] < low[d] || node.lo[d] > high[d]) disjoint = true;
                if (node.lo[d] < low[d] || node.hi[d] > high[d]) fully_covered = false;
            }
            if (disjoint) continue;
            if (fully_covered) {
                on_covered(&node);
                continue;
            }
            const Point& p = points_[node.rid];
            if (alive_[node.rid] != 0 && pointInBox(p.coord, low, high)) on_point(p);
            // Split-axis pruning: the left subtree lies at coord[axis] <=
            // split coordinate and the right at >= it (composite tie break
            // only moves equal-coordinate records).
            const int split_axis = node.axis();
            const double split_coord = points_[node.rid].coord[split_axis];
            if (node.left != kNone && low[split_axis] <= split_coord) {
                push_node(node.left);
            }
            if (node.right != kNone && high[split_axis] >= split_coord) {
                push_node(node.right);
            }
        }
    }

    bool keyLess(std::uint32_t rid_x, std::uint32_t rid_y, int axis) const noexcept {
        const double x = points_[rid_x].coord[axis];
        const double y = points_[rid_y].coord[axis];
        if (x != y) return x < y;
        const std::uint64_t tx = tie_[rid_x];
        const std::uint64_t ty = tie_[rid_y];
        if (tx != ty) return tx < ty;
        return rid_x < rid_y;
    }

    std::uint32_t allocNode() {
        if (!free_nodes_.empty()) {
            const std::uint32_t index = free_nodes_.back();
            free_nodes_.pop_back();
            return index;
        }
        nodes_.push_back(Node{});
        return static_cast<std::uint32_t>(nodes_.size() - 1);
    }

    void initLeaf(std::uint32_t ni, std::uint32_t rid, int axis,
                  std::uint32_t parent) {
        Node& node = nodes_[ni];
        node = Node{};
        node.rid = rid;
        node.setAxis(axis);
        node.parent = parent;
        node.left = node.right = kNone;
        node_of_[rid] = ni;
        finalizeNode(ni);
    }

    int chooseAxis(const std::vector<std::uint32_t>& order,
                   std::size_t left, std::size_t right, int depth) const {
        if (right - left <= 1) return depth % Dim;
        std::array<double, Dim> min_v{};
        std::array<double, Dim> max_v{};
        for (int d = 0; d < Dim; ++d) {
            min_v[d] = std::numeric_limits<double>::infinity();
            max_v[d] = -std::numeric_limits<double>::infinity();
        }
        for (std::size_t i = left; i < right; ++i) {
            const auto& c = points_[order[i]].coord;
            for (int d = 0; d < Dim; ++d) {
                min_v[d] = std::min(min_v[d], c[d]);
                max_v[d] = std::max(max_v[d], c[d]);
            }
        }
        int axis = depth % Dim;
        double best_span = -1.0;
        for (int d = 0; d < Dim; ++d) {
            const double span = max_v[d] - min_v[d];
            if (span > best_span) {
                best_span = span;
                axis = d;
            }
        }
        return axis;
    }

    std::uint32_t buildRec(std::vector<std::uint32_t>& order,
                           std::size_t left, std::size_t right, int depth) {
        if (left >= right) return kNone;
        const std::size_t mid = left + (right - left) / 2;
        const int axis = chooseAxis(order, left, right, depth);
        if (right - left > 1) {
            nth_element(order.begin() + static_cast<std::ptrdiff_t>(left),
                        order.begin() + static_cast<std::ptrdiff_t>(mid),
                        order.begin() + static_cast<std::ptrdiff_t>(right),
                        [&](std::uint32_t x, std::uint32_t y) {
                            return keyLess(x, y, axis);
                        });
        }
        const std::uint32_t rid = order[mid];
        const std::uint32_t ni = allocNode();
        Node& node = nodes_[ni];
        node = Node{};
        node.rid = rid;
        node.setAxis(axis);
        node_of_[rid] = ni;

        const std::uint32_t left_child = buildRec(order, left, mid, depth + 1);
        const std::uint32_t right_child = buildRec(order, mid + 1, right, depth + 1);
        node.left = left_child;
        node.right = right_child;
        node.parent = kNone;
        if (left_child != kNone) nodes_[left_child].parent = ni;
        if (right_child != kNone) nodes_[right_child].parent = ni;
        finalizeNode(ni);
        return ni;
    }

    void rebuildAll() {
        free_nodes_.clear();
        nodes_.clear();
        root_ = kNone;
        for (auto& node_of : node_of_) node_of = kNone;
        std::vector<std::uint32_t> order(points_.size());
        for (std::uint32_t i = 0; i < points_.size(); ++i) order[i] = i;
        if (!order.empty()) root_ = buildRec(order, 0, order.size(), 0);
    }

    void mergeChildInto(Node& node, std::uint32_t child_index) {
        const Node& child = nodes_[child_index];
        node.count += child.count;
        node.sum = detail::ddAdd(node.sum, child.sum);
        node.min_weight = std::min(node.min_weight, child.min_weight);
        node.max_weight = std::max(node.max_weight, child.max_weight);
        node.setSubtreeSize(node.subtreeSize() + child.subtreeSize());
        for (int d = 0; d < Dim; ++d) {
            node.lo[d] = std::min(node.lo[d], child.lo[d]);
            node.hi[d] = std::max(node.hi[d], child.hi[d]);
        }
    }

    void finalizeNode(std::uint32_t ni) {
        Node& node = nodes_[ni];
        const Point& p = points_[node.rid];
        for (int d = 0; d < Dim; ++d) node.lo[d] = node.hi[d] = p.coord[d];
        const bool alive = alive_[node.rid] != 0;
        node.count = alive ? 1u : 0u;
        node.sum = alive ? detail::ddFromDouble(p.weight) : detail::DD{0.0, 0.0};
        node.min_weight = alive ? p.weight : std::numeric_limits<double>::infinity();
        node.max_weight = alive ? p.weight : -std::numeric_limits<double>::infinity();
        node.setSubtreeSize(1);
        if (node.left != kNone) mergeChildInto(node, node.left);
        if (node.right != kNone) mergeChildInto(node, node.right);
    }

    void recomputePath(std::uint32_t ni) {
        while (ni != kNone) {
            finalizeNode(ni);
            ni = nodes_[ni].parent;
        }
    }

    int heightRec(std::uint32_t ni) const {
        if (ni == kNone) return 0;
        return 1 + std::max(heightRec(nodes_[ni].left),
                            heightRec(nodes_[ni].right));
    }

    // Scapegoat-style balance check along the insertion root->parent path
    // (path_ stores root ... attachment parent). Rebuild the deepest node
    // whose larger child holds more than 5/8 of the subtree.
    void rebalanceAlongPath() {
        constexpr std::uint64_t kNum = 8;
        constexpr std::uint64_t kDen = 5; // alpha = 5/8 = 0.625
        for (std::size_t i = path_.size(); i-- > 0;) {
            const std::uint32_t v = path_[i];
            const Node& node = nodes_[v];
            const std::uint32_t left_size =
                node.left == kNone ? 0u : nodes_[node.left].subtreeSize();
            const std::uint32_t right_size =
                node.right == kNone ? 0u : nodes_[node.right].subtreeSize();
            const std::uint32_t big = std::max(left_size, right_size);
            if (static_cast<std::uint64_t>(big) * kNum >
                static_cast<std::uint64_t>(node.subtreeSize()) * kDen) {
                rebuildSubtree(v);
                return;
            }
        }
    }

    void rebuildSubtree(std::uint32_t old_root) {
        const std::uint32_t old_parent = nodes_[old_root].parent;
        const bool is_left =
            old_parent != kNone && nodes_[old_parent].left == old_root;

        scratch_rids_.clear();
        scratch_idxs_.clear();
        scratch_stack_.clear();
        scratch_stack_.push_back(old_root);
        while (!scratch_stack_.empty()) {
            const std::uint32_t ni = scratch_stack_.back();
            scratch_stack_.pop_back();
            scratch_idxs_.push_back(ni);
            scratch_rids_.push_back(nodes_[ni].rid);
            if (nodes_[ni].left != kNone) scratch_stack_.push_back(nodes_[ni].left);
            if (nodes_[ni].right != kNone) scratch_stack_.push_back(nodes_[ni].right);
        }
        for (std::uint32_t ni : scratch_idxs_) free_nodes_.push_back(ni);

        const std::uint32_t new_root =
            buildRec(scratch_rids_, 0, scratch_rids_.size(), 0);
        nodes_[new_root].parent = old_parent;
        if (old_parent == kNone) {
            root_ = new_root;
        } else if (is_left) {
            nodes_[old_parent].left = new_root;
        } else {
            nodes_[old_parent].right = new_root;
        }
        recomputePath(old_parent);
    }

    std::vector<Point> points_;
    std::vector<std::uint8_t> alive_;
    std::vector<std::uint64_t> tie_;
    std::vector<std::uint32_t> node_of_;
    std::vector<Node> nodes_;
    std::vector<std::uint32_t> free_nodes_;
    detail::FlatIdMap id_map_;
    std::uint32_t root_ = kNone;
    std::uint64_t live_count_ = 0;

    // Reusable scratch storage for mutations/rebuilds (single-writer).
    std::vector<std::uint32_t> path_;
    std::vector<std::uint32_t> scratch_rids_;
    std::vector<std::uint32_t> scratch_idxs_;
    std::vector<std::uint32_t> scratch_stack_;
};

// Type-erased interface used by the runtime-dimension facade.
class IRangeEngine {
public:
    virtual ~IRangeEngine() = default;
    virtual Status bulkLoad(const std::uint64_t* ids, const double* coords,
                            const double* weights, std::size_t n) = 0;
    virtual Status insert(std::uint64_t id, const double* coords, double weight) = 0;
    virtual Status erase(std::uint64_t id) = 0;
    virtual Status setWeight(std::uint64_t id, double weight) = 0;
    virtual Status addWeight(std::uint64_t id, double delta) = 0;
    virtual Aggregate query(const double* low, const double* high) const = 0;
    virtual std::uint64_t size() const = 0;
    virtual std::size_t nodeCount() const = 0;
    virtual int treeHeight() const = 0;
    virtual void reserve(std::size_t expected) = 0;
    virtual void clear() = 0;
};

template <int Dim>
class EngineImpl final : public IRangeEngine {
public:
    explicit EngineImpl(std::size_t expected) : index_(expected) {}
    Status bulkLoad(const std::uint64_t* ids, const double* coords,
                    const double* weights, std::size_t n) override {
        return index_.bulkLoad(ids, coords, weights, n);
    }
    Status insert(std::uint64_t id, const double* coords, double weight) override {
        return index_.insert(id, coords, weight);
    }
    Status erase(std::uint64_t id) override { return index_.erase(id); }
    Status setWeight(std::uint64_t id, double weight) override {
        return index_.setWeight(id, weight);
    }
    Status addWeight(std::uint64_t id, double delta) override {
        return index_.addWeight(id, delta);
    }
    Aggregate query(const double* low, const double* high) const override {
        return index_.query(low, high);
    }
    std::uint64_t size() const override { return index_.size(); }
    std::size_t nodeCount() const override { return index_.nodeCount(); }
    int treeHeight() const override { return index_.treeHeight(); }
    void reserve(std::size_t expected) override { index_.reserve(expected); }
    void clear() override { index_.clear(); }
    RangeAggregateIndex<Dim>& core() { return index_; }
private:
    RangeAggregateIndex<Dim> index_;
};

// Runtime-dimension facade. `dim` must be in [1,4]; anything else throws
// RaggError(Status::InvalidDimension). The benchmark hot path uses
// RangeAggregateIndex<4> directly to avoid the type-erasure boundary.
class RangeAggregator {
public:
    explicit RangeAggregator(int dim) : RangeAggregator(dim, 0) {}

    RangeAggregator(int dim, std::size_t expected_records) {
        if (dim < kMinDimension || dim > kMaxDimension) {
            throw RaggError(Status::InvalidDimension,
                            "ragg: dimension must be in [1,4], got " +
                                std::to_string(dim));
        }
        dim_ = dim;
        switch (dim) {
            case 1: engine_ = std::make_unique<EngineImpl<1>>(expected_records); break;
            case 2: engine_ = std::make_unique<EngineImpl<2>>(expected_records); break;
            case 3: engine_ = std::make_unique<EngineImpl<3>>(expected_records); break;
            case 4: engine_ = std::make_unique<EngineImpl<4>>(expected_records); break;
        }
    }

    int dimension() const noexcept { return dim_; }
    std::uint64_t size() const noexcept { return engine_->size(); }
    std::size_t nodeCount() const noexcept { return engine_->nodeCount(); }
    int treeHeight() const noexcept { return engine_->treeHeight(); }
    void reserve(std::size_t expected) { engine_->reserve(expected); }
    void clear() { engine_->clear(); }

    Status bulkLoad(std::uint64_t id_count, const std::uint64_t* ids,
                    const double* coords_row_major, const double* weights) {
        return engine_->bulkLoad(ids, coords_row_major, weights,
                                static_cast<std::size_t>(id_count));
    }

    Status insert(std::uint64_t id, const double* coords, double weight) {
        return engine_->insert(id, coords, weight);
    }
    Status insert(std::uint64_t id, const std::vector<double>& coords, double weight) {
        if (static_cast<int>(coords.size()) != dim_) return Status::InvalidDimension;
        return engine_->insert(id, coords.data(), weight);
    }
    Status erase(std::uint64_t id) { return engine_->erase(id); }
    Status setWeight(std::uint64_t id, double weight) {
        return engine_->setWeight(id, weight);
    }
    Status addWeight(std::uint64_t id, double delta) {
        return engine_->addWeight(id, delta);
    }

    Aggregate query(const double* low, const double* high) const {
        return engine_->query(low, high);
    }
    Aggregate query(const std::vector<double>& low,
                     const std::vector<double>& high) const {
        if (static_cast<int>(low.size()) != dim_ ||
            static_cast<int>(high.size()) != dim_) {
            throw RaggError(Status::InvalidDimension,
                            "ragg: query bound dimension mismatch");
        }
        return engine_->query(low.data(), high.data());
    }

    template <int Dim>
    RangeAggregateIndex<Dim>& as() {
        if (Dim != dim_) {
            throw RaggError(Status::InvalidDimension, "ragg: template dimension mismatch");
        }
        return static_cast<EngineImpl<Dim>&>(*engine_).core();
    }

private:
    int dim_;
    std::unique_ptr<IRangeEngine> engine_;
};

} // namespace ragg

#endif // RAGG_RANGE_AGGREGATOR_HPP
