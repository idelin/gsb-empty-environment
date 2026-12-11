#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace signal_monitor {

using value_type = std::int64_t;
using index_type = std::int64_t;
using sum_type = __int128_t;

namespace detail {

constexpr index_type kBlockSize = 72;
constexpr std::size_t kMaxTagPieces = 4096;
using wide = __int128_t;
constexpr wide kInf = wide(1) << 100;
constexpr wide kNegInf = -kInf;
constexpr value_type kNodeInf = std::numeric_limits<value_type>::max() / 4;
constexpr value_type kNodeNegInf = -kNodeInf;

inline value_type checked_add(value_type a, value_type b) {
    value_type out;
    if (__builtin_add_overflow(a, b, &out)) {
        throw std::overflow_error("signal_monitor: 64-bit value overflow");
    }
    return out;
}

inline value_type narrow(wide v) {
    if (v < std::numeric_limits<value_type>::min() ||
        v > std::numeric_limits<value_type>::max()) {
        throw std::overflow_error("signal_monitor: 64-bit value overflow");
    }
    return static_cast<value_type>(v);
}

struct Ramp {
    wide c = 0;
    wide lo = kNegInf;
    wide hi = kInf;

    wide operator()(value_type x) const {
        wide y = static_cast<wide>(x) + c;
        return std::min(std::max(y, lo), hi);
    }
};

inline Ramp compose_ramp(Ramp outer, Ramp inner) {
    wide c = inner.c + outer.c;
    wide lo = std::max(outer.lo, inner.lo + outer.c);
    wide hi = std::min(outer.hi, inner.hi + outer.c);
    if (lo <= hi) return {c, lo, hi};
    if (inner.lo + outer.c > outer.hi) return {0, outer.hi, outer.hi};
    return {0, outer.lo, outer.lo};
}

struct Segment {
    wide x = 0;
    wide y = 0;
    int slope = 0;
};

class Piecewise {
public:
    Piecewise() = default;
    Piecewise(std::initializer_list<Segment> init) {
        for (const Segment& s : init) push_back(s);
    }
    Piecewise(const Piecewise& other) { assign(other); }
    Piecewise& operator=(const Piecewise& other) {
        if (this != &other) assign(other);
        return *this;
    }
    Piecewise(Piecewise&& other) noexcept { move_from(std::move(other)); }
    Piecewise& operator=(Piecewise&& other) noexcept {
        if (this != &other) {
            release();
            move_from(std::move(other));
        }
        return *this;
    }
    ~Piecewise() { release(); }

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
    Segment& back() noexcept { return data_[size_ - 1]; }
    const Segment& back() const noexcept { return data_[size_ - 1]; }
    Segment& operator[](std::size_t i) noexcept { return data_[i]; }
    const Segment& operator[](std::size_t i) const noexcept { return data_[i]; }
    Segment* begin() noexcept { return data_; }
    const Segment* begin() const noexcept { return data_; }
    Segment* end() noexcept { return data_ + size_; }
    const Segment* end() const noexcept { return data_ + size_; }

    void reserve(std::size_t n) {
        if (n > capacity_) grow(n);
    }

    void push_back(const Segment& s) {
        if (size_ == capacity_) grow(capacity_ * 2);
        data_[size_++] = s;
    }

private:
    static constexpr std::size_t kInline = 8;

    Segment inline_[kInline]{};
    Segment* data_ = inline_;
    std::size_t size_ = 0;
    std::size_t capacity_ = kInline;

    void grow(std::size_t n) {
        Segment* next = new Segment[n];
        for (std::size_t i = 0; i < size_; ++i) next[i] = data_[i];
        if (data_ != inline_) delete[] data_;
        data_ = next;
        capacity_ = n;
    }

    void release() {
        if (data_ != inline_) delete[] data_;
        data_ = inline_;
        size_ = 0;
        capacity_ = kInline;
    }

    void assign(const Piecewise& other) {
        if (other.size_ > capacity_) grow(other.size_);
        for (std::size_t i = 0; i < other.size_; ++i) data_[i] = other.data_[i];
        size_ = other.size_;
    }

    void move_from(Piecewise&& other) noexcept {
        if (other.data_ == other.inline_) {
            for (std::size_t i = 0; i < other.size_; ++i) inline_[i] = other.data_[i];
            size_ = other.size_;
            data_ = inline_;
            capacity_ = kInline;
            other.size_ = 0;
        } else {
            data_ = other.data_;
            size_ = other.size_;
            capacity_ = other.capacity_;
            other.data_ = other.inline_;
            other.size_ = 0;
            other.capacity_ = kInline;
        }
    }
};

inline wide pw_eval(const Piecewise& f, wide x) {
    std::size_t lo = 0, hi = f.size();
    while (lo + 1 < hi) {
        std::size_t mid = (lo + hi) >> 1;
        if (f[mid].x <= x) lo = mid;
        else hi = mid;
    }
    return f[lo].y + static_cast<wide>(f[lo].slope) * (x - f[lo].x);
}

inline int pw_slope(const Piecewise& f, wide x) {
    std::size_t lo = 0, hi = f.size();
    while (lo + 1 < hi) {
        std::size_t mid = (lo + hi) >> 1;
        if (f[mid].x <= x) lo = mid;
        else hi = mid;
    }
    return f[lo].slope;
}

inline void pw_add(Piecewise& out, wide x, wide y, int slope) {
    if (!out.empty()) {
        Segment& last = out.back();
        if (last.x == x) {
            last.y = y;
            last.slope = slope;
            return;
        }
        wide at = last.y + static_cast<wide>(last.slope) * (x - last.x);
        if (last.slope == slope && at == y) return;
    }
    out.push_back({x, y, slope});
}

inline Piecewise pw_identity() {
    return Piecewise{{kNegInf, kNegInf, 1}};
}

inline Piecewise pw_from_ramp(Ramp r) {
    Piecewise f;
    if (r.lo >= r.hi) {
        f.push_back({kNegInf, r.lo, 0});
        return f;
    }
    wide x1 = r.lo - r.c, x2 = r.hi - r.c;
    f.push_back({kNegInf, r.lo, 0});
    pw_add(f, x1, r.lo, 1);
    pw_add(f, x2, r.hi, 0);
    return f;
}

inline Piecewise pw_max(const Piecewise& a, const Piecewise& b) {
    Piecewise out;
    out.reserve((a.size() + b.size()) * 2);
    std::size_t ia = 0, ib = 0;
    wide x0 = kNegInf;
    while (x0 < kInf) {
        wide xa = ia + 1 < a.size() ? a[ia + 1].x : kInf;
        wide xb = ib + 1 < b.size() ? b[ib + 1].x : kInf;
        wide x1 = std::min(xa, xb);
        if (x1 <= x0) {
            if (xa == x1 && ia + 1 < a.size()) ++ia;
            if (xb == x1 && ib + 1 < b.size()) ++ib;
            continue;
        }
        wide fa = a[ia].y + static_cast<wide>(a[ia].slope) * (x0 - a[ia].x);
        wide fb = b[ib].y + static_cast<wide>(b[ib].slope) * (x0 - b[ib].x);
        int sa = a[ia].slope, sb = b[ib].slope;
        if (sa == sb) {
            if (fa >= fb) pw_add(out, x0, fa, sa);
            else pw_add(out, x0, fb, sb);
        } else if (fa == fb) {
            pw_add(out, x0, fa, std::max(sa, sb));
        } else if (fa > fb) {
            if (sa > sb) {
                pw_add(out, x0, fa, sa);
            } else {
                wide cross = x0 + (fa - fb);
                if (cross < x1) {
                    pw_add(out, x0, fa, sa);
                    pw_add(out, cross, fb + (cross - x0), sb);
                } else {
                    pw_add(out, x0, fa, sa);
                }
            }
        } else {
            if (sb > sa) {
                pw_add(out, x0, fb, sb);
            } else {
                wide cross = x0 + (fb - fa);
                if (cross < x1) {
                    pw_add(out, x0, fb, sb);
                    pw_add(out, cross, fa + (cross - x0), sa);
                } else {
                    pw_add(out, x0, fb, sb);
                }
            }
        }
        x0 = x1;
        if (xa == x1 && ia + 1 < a.size()) ++ia;
        if (xb == x1 && ib + 1 < b.size()) ++ib;
    }
    return out;
}

inline Piecewise pw_max_ramp(const Piecewise& f, Ramp r) {
    return pw_max(f, pw_from_ramp(r));
}

inline Piecewise pw_compose(const Piecewise& outer, Ramp inner) {
    if (inner.lo >= inner.hi) {
        return Piecewise{{kNegInf, pw_eval(outer, inner.lo), 0}};
    }
    Piecewise out;
    wide x1 = inner.lo - inner.c, x2 = inner.hi - inner.c;
    pw_add(out, kNegInf, pw_eval(outer, inner.lo), 0);
    pw_add(out, x1, pw_eval(outer, inner.lo), pw_slope(outer, inner.lo));
    for (const Segment& s : outer) {
        if (s.x > inner.lo && s.x < inner.hi) {
            pw_add(out, s.x - inner.c, s.y, s.slope);
        }
    }
    pw_add(out, x2, pw_eval(outer, inner.hi), 0);
    return out;
}

}  // namespace detail

class RangeSignalEngine {
public:
    RangeSignalEngine() = default;

    explicit RangeSignalEngine(std::span<const value_type> values)
        : values_(values.begin(), values.end()), history_(values.begin(), values.end()) {
        size_ = values_.size();
        block_count_ = (size_ + detail::kBlockSize - 1) / detail::kBlockSize;
        if (block_count_ != 0) {
            tree_.reserve(block_count_ * 2);
            root_ = build(0, block_count_);
        }
    }

    explicit RangeSignalEngine(const std::vector<value_type>& values)
        : RangeSignalEngine(std::span<const value_type>(values.data(), values.size())) {}

    RangeSignalEngine(std::initializer_list<value_type> values)
        : RangeSignalEngine(std::span<const value_type>(values.begin(), values.size())) {}

    RangeSignalEngine(const RangeSignalEngine&) = delete;
    RangeSignalEngine& operator=(const RangeSignalEngine&) = delete;
    RangeSignalEngine(RangeSignalEngine&&) noexcept = default;
    RangeSignalEngine& operator=(RangeSignalEngine&&) noexcept = default;

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }

    void range_chmin(index_type l, index_type r, value_type upper) {
        validate_range(l, r, true);
        update(root_, l, r, Op::chmin, upper);
    }

    void range_chmax(index_type l, index_type r, value_type lower) {
        validate_range(l, r, true);
        update(root_, l, r, Op::chmax, lower);
    }

    void range_add(index_type l, index_type r, value_type delta) {
        validate_range(l, r, true);
        update(root_, l, r, Op::add, delta);
    }

    [[nodiscard]] sum_type range_sum(index_type l, index_type r) {
        validate_range(l, r, false);
        return query_sum(root_, l, r);
    }

    [[nodiscard]] value_type range_max(index_type l, index_type r) {
        validate_range(l, r, false);
        return query_max(root_, l, r);
    }

    [[nodiscard]] value_type range_min(index_type l, index_type r) {
        validate_range(l, r, false);
        return query_min(root_, l, r);
    }

    [[nodiscard]] value_type range_historical_max(index_type l, index_type r) {
        validate_range(l, r, false);
        return query_history(root_, l, r);
    }

    [[nodiscard]] value_type range_hist_max(index_type l, index_type r) {
        return range_historical_max(l, r);
    }

    [[nodiscard]] value_type range_historical_value(index_type pos) {
        validate_point(pos);
        return range_historical_max(pos, pos + 1);
    }

    [[nodiscard]] value_type range_value(index_type pos) {
        validate_point(pos);
        return range_max(pos, pos + 1);
    }

    void chmin(index_type l, index_type r, value_type upper) { range_chmin(l, r, upper); }
    void chmax(index_type l, index_type r, value_type lower) { range_chmax(l, r, lower); }
    void add(index_type l, index_type r, value_type delta) { range_add(l, r, delta); }
    [[nodiscard]] sum_type sum(index_type l, index_type r) { return range_sum(l, r); }
    [[nodiscard]] value_type max(index_type l, index_type r) { return range_max(l, r); }
    [[nodiscard]] value_type min(index_type l, index_type r) { return range_min(l, r); }
    [[nodiscard]] value_type history_max(index_type l, index_type r) {
        return range_historical_max(l, r);
    }
    [[nodiscard]] sum_type query_sum(index_type l, index_type r) { return range_sum(l, r); }
    [[nodiscard]] value_type query_max(index_type l, index_type r) { return range_max(l, r); }
    [[nodiscard]] value_type query_historical_max(index_type l, index_type r) {
        return range_historical_max(l, r);
    }
    [[nodiscard]] value_type query_history_max(index_type l, index_type r) {
        return range_historical_max(l, r);
    }

    [[nodiscard]] std::vector<value_type> snapshot() {
        std::vector<value_type> out = values_;
        if (root_ >= 0) materialize(root_, out);
        return out;
    }

private:
    enum class Op { add, chmin, chmax };

    struct Node {
        int lblock = 0;
        int rblock = 0;
        int left = -1;
        int right = -1;
        sum_type sum = 0;
        value_type mx = detail::kNodeNegInf;
        value_type mx2 = detail::kNodeNegInf;
        int mxc = 0;
        value_type mn = detail::kNodeInf;
        value_type mn2 = detail::kNodeInf;
        int mnc = 0;
        value_type hmax = detail::kNodeNegInf;
        detail::Ramp cur;
        detail::Piecewise hist = detail::pw_identity();
    };

    std::vector<value_type> values_;
    std::vector<value_type> history_;
    std::vector<Node> tree_;
    std::size_t size_ = 0;
    std::size_t block_count_ = 0;
    int root_ = -1;

    static value_type block_begin(int block) {
        return static_cast<value_type>(block) * static_cast<value_type>(detail::kBlockSize);
    }

    value_type block_end(int block) const {
        return std::min<value_type>(
            block_begin(block) + static_cast<value_type>(detail::kBlockSize),
            static_cast<value_type>(size_));
    }

    value_type node_begin(int p) const {
        return block_begin(tree_[p].lblock);
    }

    value_type node_end(int p) const {
        return block_end(tree_[p].rblock - 1);
    }

    int node_length(int p) const {
        return static_cast<int>(node_end(p) - node_begin(p));
    }

    bool is_leaf(int p) const noexcept { return tree_[p].left < 0; }

    int build(int lblock, int rblock) {
        int p = static_cast<int>(tree_.size());
        tree_.emplace_back();
        tree_[p].lblock = lblock;
        tree_[p].rblock = rblock;
        if (rblock - lblock == 1) {
            recompute_leaf(p);
        } else {
            int mid = (lblock + rblock) >> 1;
            int left = build(lblock, mid);
            int right = build(mid, rblock);
            tree_[p].left = left;
            tree_[p].right = right;
            pull(p);
        }
        return p;
    }

    void recompute_leaf(int p) {
        Node& node = tree_[p];
        int begin = static_cast<int>(block_begin(node.lblock));
        int end = static_cast<int>(block_end(node.lblock));
        node.sum = 0;
        node.mx = detail::kNodeNegInf;
        node.mx2 = detail::kNodeNegInf;
        node.mn = detail::kNodeInf;
        node.mn2 = detail::kNodeInf;
        node.mxc = 0;
        node.mnc = 0;
        node.hmax = detail::kNodeNegInf;
        for (int i = begin; i < end; ++i) {
            value_type v = values_[i];
            node.sum += static_cast<sum_type>(v);
            node.hmax = std::max(node.hmax, history_[i]);
            if (v > node.mx) {
                node.mx2 = node.mx;
                node.mx = v;
                node.mxc = 1;
            } else if (v == node.mx) {
                ++node.mxc;
            } else if (v > node.mx2) {
                node.mx2 = v;
            }
            if (v < node.mn) {
                node.mn2 = node.mn;
                node.mn = v;
                node.mnc = 1;
            } else if (v == node.mn) {
                ++node.mnc;
            } else if (v < node.mn2) {
                node.mn2 = v;
            }
        }
    }

    void pull(int p) {
        Node& parent = tree_[p];
        const Node& a = tree_[parent.left];
        const Node& b = tree_[parent.right];
        parent.sum = a.sum + b.sum;
        parent.hmax = std::max(a.hmax, b.hmax);
        if (a.mx > b.mx) {
            parent.mx = a.mx;
            parent.mxc = a.mxc;
            parent.mx2 = std::max(a.mx2, b.mx);
        } else if (a.mx < b.mx) {
            parent.mx = b.mx;
            parent.mxc = b.mxc;
            parent.mx2 = std::max(b.mx2, a.mx);
        } else {
            parent.mx = a.mx;
            parent.mxc = a.mxc + b.mxc;
            parent.mx2 = std::max(a.mx2, b.mx2);
        }
        if (a.mn < b.mn) {
            parent.mn = a.mn;
            parent.mnc = a.mnc;
            parent.mn2 = std::min(a.mn2, b.mn);
        } else if (a.mn > b.mn) {
            parent.mn = b.mn;
            parent.mnc = b.mnc;
            parent.mn2 = std::min(b.mn2, a.mn);
        } else {
            parent.mn = a.mn;
            parent.mnc = a.mnc + b.mnc;
            parent.mn2 = std::min(a.mn2, b.mn2);
        }
    }

    void set_uniform_stats(int p, value_type x) {
        Node& node = tree_[p];
        int len = node_length(p);
        node.sum = static_cast<sum_type>(x) * len;
        node.mx = node.mn = x;
        node.mx2 = detail::kNodeNegInf;
        node.mn2 = detail::kNodeInf;
        node.mxc = node.mnc = len;
    }

    void lower_max_class(Node& node, value_type x) {
        value_type old = node.mx;
        node.sum += static_cast<sum_type>(x - old) * node.mxc;
        node.mx = x;
        if (node.mn2 == old) node.mn2 = x;
    }

    void raise_min_class(Node& node, value_type x) {
        value_type old = node.mn;
        node.sum += static_cast<sum_type>(x - old) * node.mnc;
        node.mn = x;
        if (node.mx2 == old) node.mx2 = x;
    }

    void add_stats(int p, value_type delta) {
        if (delta == 0) return;
        Node& node = tree_[p];
        node.sum += static_cast<sum_type>(delta) * node_length(p);
        node.mx = detail::checked_add(node.mx, delta);
        if (node.mx2 != detail::kNodeNegInf) node.mx2 = detail::checked_add(node.mx2, delta);
        node.mn = detail::checked_add(node.mn, delta);
        if (node.mn2 != detail::kNodeInf) node.mn2 = detail::checked_add(node.mn2, delta);
    }

    void apply_current_to_stats(int p, detail::Ramp cur) {
        if (cur.lo == cur.hi) {
            set_uniform_stats(p, cur.lo);
            return;
        }
        add_stats(p, cur.c);
        Node& node = tree_[p];
        if (cur.hi != detail::kInf && static_cast<detail::wide>(node.mx) > cur.hi) {
            if (node.mx == node.mn) set_uniform_stats(p, detail::narrow(cur.hi));
            else lower_max_class(node, detail::narrow(cur.hi));
        }
        if (cur.lo != detail::kNegInf && static_cast<detail::wide>(node.mn) < cur.lo) {
            if (node.mx == node.mn) set_uniform_stats(p, detail::narrow(cur.lo));
            else raise_min_class(node, detail::narrow(cur.lo));
        }
    }

    void apply_tag_to_leaf(int p, const detail::Ramp& cur, const detail::Piecewise& hist) {
        Node& node = tree_[p];
        int begin = static_cast<int>(block_begin(node.lblock));
        int end = static_cast<int>(block_end(node.lblock));
        for (int i = begin; i < end; ++i) {
            value_type old = values_[i];
            value_type peak = detail::narrow(detail::pw_eval(hist, old));
            value_type next = detail::narrow(cur(old));
            history_[i] = std::max(history_[i], std::max(peak, next));
            values_[i] = next;
        }
        recompute_leaf(p);
    }

    void push(int p) {
        Node& parent = tree_[p];
        if (is_leaf(p)) return;
        const detail::Ramp cur = parent.cur;
        const detail::Piecewise hist = std::move(parent.hist);
        for (int child_id : {parent.left, parent.right}) {
            Node& child = tree_[child_id];
            if (is_leaf(child_id)) {
                apply_tag_to_leaf(child_id, cur, hist);
                continue;
            }
            value_type child_peak = detail::narrow(detail::pw_eval(hist, child.mx));
            child.hmax = std::max(child.hmax, child_peak);
            detail::Ramp old_cur = child.cur;
            detail::Piecewise old_hist = std::move(child.hist);
            child.cur = detail::compose_ramp(cur, old_cur);
            child.hist = detail::pw_max(old_hist, detail::pw_compose(hist, old_cur));
            apply_current_to_stats(child_id, cur);
            child.hmax = std::max(child.hmax, child.mx);
        }
        parent.cur = {};
        parent.hist = detail::pw_identity();
        pull(p);
    }

    void compact(int p) {
        if (is_leaf(p)) return;
        if (tree_[p].hist.size() <= detail::kMaxTagPieces) return;
        push(p);
        compact(tree_[p].left);
        compact(tree_[p].right);
        pull(p);
    }

    void apply_full(int p, Op op, value_type x) {
        Node& node = tree_[p];
        if (op == Op::add) {
            add_stats(p, x);
            node.cur.c += x;
            if (node.cur.lo != detail::kNegInf) node.cur.lo += x;
            if (node.cur.hi != detail::kInf) node.cur.hi += x;
            node.hmax = std::max(node.hmax, node.mx);
            if (x > 0) node.hist = detail::pw_max_ramp(node.hist, node.cur);
            compact(p);
            return;
        }

        if (op == Op::chmin) {
            if (x >= node.mx) return;
            if (node.mx == node.mn || x <= node.mn) {
                set_uniform_stats(p, x);
                node.cur = {0, x, x};
                return;
            }
            if (x > node.mx2) {
                lower_max_class(node, x);
                node.cur = detail::compose_ramp({0, detail::kNegInf, x}, node.cur);
                return;
            }
        } else {
            if (x <= node.mn) return;
            if (node.mx == node.mn || x >= node.mx) {
                set_uniform_stats(p, x);
                node.cur = {0, x, x};
                node.hmax = std::max(node.hmax, x);
                node.hist = detail::pw_max_ramp(node.hist, node.cur);
                compact(p);
                return;
            }
            if (x < node.mn2) {
                raise_min_class(node, x);
                node.cur = detail::compose_ramp({0, x, detail::kInf}, node.cur);
                node.hmax = std::max(node.hmax, node.mx);
                node.hist = detail::pw_max_ramp(node.hist, node.cur);
                compact(p);
                return;
            }
        }

        push(p);
        update(node.left, node_begin(node.left), node_end(node.left), op, x);
        update(node.right, node_begin(node.right), node_end(node.right), op, x);
        pull(p);
    }

    void update(int p, index_type ql, index_type qr, Op op, value_type x) {
        if (p < 0 || ql >= qr) return;
        Node& node = tree_[p];
        if (qr <= node_begin(p) || node_end(p) <= ql) return;
        if (is_leaf(p)) {
            int begin = std::max<int>(static_cast<int>(ql), static_cast<int>(block_begin(node.lblock)));
            int end = std::min<int>(static_cast<int>(qr), static_cast<int>(block_end(node.lblock)));
            for (int i = begin; i < end; ++i) {
                value_type v = values_[i];
                if (op == Op::add) {
                    v = detail::checked_add(v, x);
                } else if (op == Op::chmin) {
                    v = std::min(v, x);
                } else {
                    v = std::max(v, x);
                }
                values_[i] = v;
                history_[i] = std::max(history_[i], v);
            }
            recompute_leaf(p);
            return;
        }
        if (ql <= node_begin(p) && node_end(p) <= qr) {
            apply_full(p, op, x);
            return;
        }
        push(p);
        update(node.left, ql, qr, op, x);
        update(node.right, ql, qr, op, x);
        pull(p);
    }

    sum_type query_sum(int p, index_type ql, index_type qr) {
        Node& node = tree_[p];
        if (qr <= node_begin(p) || node_end(p) <= ql) return 0;
        if (ql <= node_begin(p) && node_end(p) <= qr) return node.sum;
        if (is_leaf(p)) {
            int begin = std::max<int>(static_cast<int>(ql), static_cast<int>(block_begin(node.lblock)));
            int end = std::min<int>(static_cast<int>(qr), static_cast<int>(block_end(node.lblock)));
            sum_type out = 0;
            for (int i = begin; i < end; ++i) out += values_[i];
            return out;
        }
        push(p);
        return query_sum(node.left, ql, qr) + query_sum(node.right, ql, qr);
    }

    value_type query_max(int p, index_type ql, index_type qr) {
        Node& node = tree_[p];
        if (qr <= node_begin(p) || node_end(p) <= ql) return detail::kNodeNegInf;
        if (ql <= node_begin(p) && node_end(p) <= qr) return node.mx;
        if (is_leaf(p)) {
            int begin = std::max<int>(static_cast<int>(ql), static_cast<int>(block_begin(node.lblock)));
            int end = std::min<int>(static_cast<int>(qr), static_cast<int>(block_end(node.lblock)));
            value_type out = detail::kNodeNegInf;
            for (int i = begin; i < end; ++i) out = std::max(out, values_[i]);
            return out;
        }
        push(p);
        return std::max(query_max(node.left, ql, qr), query_max(node.right, ql, qr));
    }

    value_type query_min(int p, index_type ql, index_type qr) {
        Node& node = tree_[p];
        if (qr <= node_begin(p) || node_end(p) <= ql) return detail::kNodeInf;
        if (ql <= node_begin(p) && node_end(p) <= qr) return node.mn;
        if (is_leaf(p)) {
            int begin = std::max<int>(static_cast<int>(ql), static_cast<int>(block_begin(node.lblock)));
            int end = std::min<int>(static_cast<int>(qr), static_cast<int>(block_end(node.lblock)));
            value_type out = detail::kNodeInf;
            for (int i = begin; i < end; ++i) out = std::min(out, values_[i]);
            return out;
        }
        push(p);
        return std::min(query_min(node.left, ql, qr), query_min(node.right, ql, qr));
    }

    value_type query_history(int p, index_type ql, index_type qr) {
        Node& node = tree_[p];
        if (qr <= node_begin(p) || node_end(p) <= ql) return detail::kNodeNegInf;
        if (ql <= node_begin(p) && node_end(p) <= qr) return node.hmax;
        if (is_leaf(p)) {
            int begin = std::max<int>(static_cast<int>(ql), static_cast<int>(block_begin(node.lblock)));
            int end = std::min<int>(static_cast<int>(qr), static_cast<int>(block_end(node.lblock)));
            value_type out = detail::kNodeNegInf;
            for (int i = begin; i < end; ++i) out = std::max(out, history_[i]);
            return out;
        }
        push(p);
        return std::max(query_history(node.left, ql, qr), query_history(node.right, ql, qr));
    }

    void materialize(int p, std::vector<value_type>& out) {
        Node& node = tree_[p];
        if (is_leaf(p)) {
            int begin = static_cast<int>(block_begin(node.lblock));
            int end = static_cast<int>(block_end(node.lblock));
            std::copy(values_.begin() + begin, values_.begin() + end, out.begin() + begin);
            return;
        }
        push(p);
        materialize(node.left, out);
        materialize(node.right, out);
    }

    void validate_range(index_type l, index_type r, bool require_nonempty) const {
        if (l < 0 || r < 0 || l > r || static_cast<std::size_t>(r) > size_) {
            throw std::out_of_range("signal_monitor: invalid range");
        }
        if (require_nonempty && l == r) {
            throw std::out_of_range("signal_monitor: empty range");
        }
    }

    void validate_point(index_type pos) const {
        if (pos < 0 || static_cast<std::size_t>(pos) >= size_) {
            throw std::out_of_range("signal_monitor: invalid index");
        }
    }
};

using DynamicIntervalEngine = RangeSignalEngine;
using SignalMonitor = RangeSignalEngine;
using SegmentTreeBeats = RangeSignalEngine;
using RangeChminChmaxAddSumHistMax = RangeSignalEngine;

inline std::string to_string(sum_type value) {
    if (value == 0) return "0";
    bool negative = value < 0;
    unsigned __int128 v = negative ? static_cast<unsigned __int128>(-(value + 1)) + 1
                                   : static_cast<unsigned __int128>(value);
    std::string out;
    while (v != 0) {
        out.push_back(static_cast<char>('0' + static_cast<int>(v % 10)));
        v /= 10;
    }
    if (negative) out.push_back('-');
    std::reverse(out.begin(), out.end());
    return out;
}

}  // namespace signal_monitor
