#include "planar/planarity.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <limits>
#include <numeric>
#include <queue>
#include <tuple>
#include <utility>

namespace planar {
namespace {

struct SimpleData {
    std::vector<Vertex> u;
    std::vector<Vertex> v;
    std::vector<EdgeId> primary;
    std::vector<EdgeId> edge_to_simple;
};

inline std::uint64_t edge_key(Vertex a, Vertex b) {
    if (a > b) {
        std::swap(a, b);
    }
    return (static_cast<std::uint64_t>(a) << 32) | b;
}

SimpleData build_simple_graph(Vertex n, const std::vector<InputEdge>& edges) {
    struct KeyedEdge {
        std::uint64_t key;
        EdgeId id;
    };

    SimpleData out;
    out.edge_to_simple.assign(edges.size(), kInvalidEdge);

    std::vector<KeyedEdge> keyed;
    keyed.reserve(edges.size());
    for (EdgeId i = 0; i < edges.size(); ++i) {
        const auto& e = edges[i];
        if (e.u == e.v) {
            continue;
        }
        keyed.push_back({edge_key(e.u, e.v), i});
    }
    std::sort(keyed.begin(), keyed.end(), [](const KeyedEdge& a, const KeyedEdge& b) {
        return a.key != b.key ? a.key < b.key : a.id < b.id;
    });

    out.u.reserve(keyed.size());
    out.v.reserve(keyed.size());
    out.primary.reserve(keyed.size());

    for (std::size_t i = 0; i < keyed.size();) {
        const std::uint64_t key = keyed[i].key;
        const Vertex a = static_cast<Vertex>(key >> 32);
        const Vertex b = static_cast<Vertex>(key & 0xffffffffu);
        const EdgeId se = static_cast<EdgeId>(out.u.size());
        out.u.push_back(a);
        out.v.push_back(b);
        out.primary.push_back(keyed[i].id);
        for (; i < keyed.size() && keyed[i].key == key; ++i) {
            out.edge_to_simple[keyed[i].id] = se;
        }
    }
    (void)n;
    return out;
}

struct Frame {
    int v;
    int idx;
};

class LRPlanarity {
public:
    LRPlanarity(Vertex n, const std::vector<Vertex>& u, const std::vector<Vertex>& v)
        : n_(static_cast<int>(n)),
          m_(static_cast<int>(u.size())),
          edge_u_(u),
          edge_v_(v) {}

    bool run(bool make_embedding) {
        if (n_ <= 0) {
            planar_ = true;
            if (make_embedding) {
                next_local_.assign(0, kInvalidDart);
                first_local_.assign(0, kInvalidDart);
            }
            return true;
        }
        if (n_ > 2 && static_cast<std::int64_t>(m_) > 3LL * n_ - 6) {
            planar_ = false;
            return false;
        }
        build_adjacency();
        orient();
        if (!test()) {
            planar_ = false;
            return false;
        }
        planar_ = true;
        if (make_embedding) {
            build_embedding();
        }
        return true;
    }

    [[nodiscard]] bool planar() const { return planar_; }
    [[nodiscard]] const std::vector<Dart>& next_local() const { return next_local_; }
    [[nodiscard]] const std::vector<Dart>& first_local() const { return first_local_; }

private:
    struct Interval {
        int low = -1;
        int high = -1;

        [[nodiscard]] bool empty() const { return low == -1 && high == -1; }
        void swap_with(Interval& other) {
            std::swap(low, other.low);
            std::swap(high, other.high);
        }
    };

    struct ConflictPair {
        Interval left;
        Interval right;

        void swap_sides() { left.swap_with(right); }
    };

    [[nodiscard]] int other_end(int e, int x) const {
        return static_cast<int>(edge_u_[e]) == x ? static_cast<int>(edge_v_[e])
                                                 : static_cast<int>(edge_u_[e]);
    }

    [[nodiscard]] Dart local_dart(int e, int from) const {
        return static_cast<int>(edge_u_[e]) == from ? static_cast<Dart>(2 * e)
                                                    : static_cast<Dart>(2 * e + 1);
    }

    void build_adjacency() {
        adjacency_begin_.assign(n_ + 1, 0);
        for (int e = 0; e < m_; ++e) {
            ++adjacency_begin_[edge_u_[e] + 1];
            ++adjacency_begin_[edge_v_[e] + 1];
        }
        for (int i = 0; i < n_; ++i) {
            adjacency_begin_[i + 1] += adjacency_begin_[i];
        }
        adjacency_.resize(static_cast<std::size_t>(2) * m_);
        std::vector<int> cursor(adjacency_begin_.begin(), adjacency_begin_.end() - 1);
        for (int e = 0; e < m_; ++e) {
            adjacency_[cursor[edge_u_[e]]++] = e;
            adjacency_[cursor[edge_v_[e]]++] = e;
        }
    }

    void process_edge(int e) {
        const int v = tail_[e];
        nesting_[e] = 2 * lowpt_[e] + (lowpt2_[e] < height_[v] ? 1 : 0);
        const int pe = parent_edge_[v];
        if (pe == -1) {
            return;
        }
        if (lowpt_[e] < lowpt_[pe]) {
            lowpt2_[pe] = std::min(lowpt_[pe], lowpt2_[e]);
            lowpt_[pe] = lowpt_[e];
        } else if (lowpt_[e] > lowpt_[pe]) {
            lowpt2_[pe] = std::min(lowpt2_[pe], lowpt_[e]);
        } else {
            lowpt2_[pe] = std::min(lowpt2_[pe], lowpt2_[e]);
        }
    }

    void orient() {
        height_.assign(n_, -1);
        parent_edge_.assign(n_, -1);
        parent_vertex_.assign(n_, -1);
        tail_.assign(m_, -1);
        head_.assign(m_, -1);
        lowpt_.assign(m_, 0);
        lowpt2_.assign(m_, 0);
        nesting_.assign(m_, 0);
        oriented_.assign(m_, 0);
        roots_.clear();

        std::vector<Frame> stack;
        stack.reserve(static_cast<std::size_t>(n_));
        for (int root = 0; root < n_; ++root) {
            if (height_[root] != -1) {
                continue;
            }
            roots_.push_back(root);
            height_[root] = 0;
            stack.push_back({root, adjacency_begin_[root]});
            while (!stack.empty()) {
                Frame& f = stack.back();
                const int v = f.v;
                if (f.idx == adjacency_begin_[v + 1]) {
                    const int pe = parent_edge_[v];
                    stack.pop_back();
                    if (pe != -1) {
                        process_edge(pe);
                    }
                    continue;
                }
                const int e = adjacency_[f.idx++];
                if (oriented_[e]) {
                    continue;
                }
                const int w = other_end(e, v);
                oriented_[e] = 1;
                tail_[e] = v;
                head_[e] = w;
                lowpt_[e] = height_[v];
                lowpt2_[e] = height_[v];
                if (height_[w] == -1) {
                    parent_edge_[w] = e;
                    parent_vertex_[w] = v;
                    height_[w] = height_[v] + 1;
                    stack.push_back({w, adjacency_begin_[w]});
                } else {
                    lowpt_[e] = height_[w];
                    process_edge(e);
                }
            }
        }

        // The test phase only needs outgoing arcs.
        outgoing_begin_.assign(n_ + 1, 0);
        for (int e = 0; e < m_; ++e) {
            ++outgoing_begin_[tail_[e] + 1];
        }
        for (int i = 0; i < n_; ++i) {
            outgoing_begin_[i + 1] += outgoing_begin_[i];
        }
        outgoing_.resize(m_);
        std::vector<int> cursor(outgoing_begin_.begin(), outgoing_begin_.end() - 1);
        for (int e = 0; e < m_; ++e) {
            outgoing_[cursor[tail_[e]]++] = e;
        }
        for (int v = 0; v < n_; ++v) {
            std::sort(outgoing_.begin() + outgoing_begin_[v],
                      outgoing_.begin() + outgoing_begin_[v + 1],
                      [&](int a, int b) {
                          return nesting_[a] != nesting_[b] ? nesting_[a] < nesting_[b]
                                                            : a < b;
                      });
        }
    }

    [[nodiscard]] int new_pair() {
        pairs_.push_back({});
        return static_cast<int>(pairs_.size()) - 1;
    }

    [[nodiscard]] bool interval_conflicts(const Interval& interval, int b) const {
        return !interval.empty() && lowpt_[interval.high] > lowpt_[b];
    }

    [[nodiscard]] int pair_lowest(int p) const {
        const auto& q = pairs_[p];
        if (q.left.empty()) {
            return lowpt_[q.right.low];
        }
        if (q.right.empty()) {
            return lowpt_[q.left.low];
        }
        return std::min(lowpt_[q.left.low], lowpt_[q.right.low]);
    }

    int top_pair() const {
        return conflict_stack_.empty() ? -1 : conflict_stack_.back();
    }

    bool add_constraints(int ei, int e) {
        const int p = new_pair();
        while (true) {
            assert(!conflict_stack_.empty());
            const int q_id = conflict_stack_.back();
            conflict_stack_.pop_back();
            ConflictPair& q = pairs_[q_id];
            if (!q.left.empty()) {
                q.swap_sides();
            }
            if (!q.left.empty()) {
                return false;
            }
            if (q.right.empty()) {
                continue;
            }
            if (lowpt_[q.right.low] > lowpt_[e]) {
                if (pairs_[p].right.empty()) {
                    pairs_[p].right = q.right;
                } else if (pairs_[p].right.low != -1) {
                    ref_[pairs_[p].right.low] = q.right.high;
                }
                pairs_[p].right.low = q.right.low;
            } else {
                ref_[q.right.low] = lowpt_edge_[e];
            }
            if (top_pair() == stack_bottom_[ei]) {
                break;
            }
        }

        while (!conflict_stack_.empty()) {
            const int q_id = conflict_stack_.back();
            const auto& q_top = pairs_[q_id];
            if (!interval_conflicts(q_top.left, ei) &&
                !interval_conflicts(q_top.right, ei)) {
                break;
            }
            conflict_stack_.pop_back();
            ConflictPair& q = pairs_[q_id];
            if (interval_conflicts(q.right, ei)) {
                q.swap_sides();
            }
            if (interval_conflicts(q.right, ei)) {
                return false;
            }
            if (pairs_[p].right.low != -1) {
                ref_[pairs_[p].right.low] = q.right.high;
            }
            if (q.right.low != -1) {
                pairs_[p].right.low = q.right.low;
            }
            if (pairs_[p].left.empty()) {
                pairs_[p].left = q.left;
            } else if (pairs_[p].left.low != -1) {
                ref_[pairs_[p].left.low] = q.left.high;
            }
            pairs_[p].left.low = q.left.low;
        }

        if (!pairs_[p].left.empty() || !pairs_[p].right.empty()) {
            conflict_stack_.push_back(p);
        }
        return true;
    }

    void remove_back_edges(int e) {
        const int u = tail_[e];
        while (!conflict_stack_.empty() &&
               pair_lowest(conflict_stack_.back()) == height_[u]) {
            const int p_id = conflict_stack_.back();
            conflict_stack_.pop_back();
            const auto& p = pairs_[p_id];
            if (p.left.low != -1) {
                side_[p.left.low] = -1;
            }
        }

        if (!conflict_stack_.empty()) {
            const int p_id = conflict_stack_.back();
            conflict_stack_.pop_back();
            ConflictPair& p = pairs_[p_id];
            while (p.left.high != -1 && head_[p.left.high] == u) {
                p.left.high = ref_[p.left.high];
            }
            if (p.left.high == -1 && p.left.low != -1) {
                ref_[p.left.low] = p.right.low;
                side_[p.left.low] = -1;
                p.left.low = -1;
            }
            while (p.right.high != -1 && head_[p.right.high] == u) {
                p.right.high = ref_[p.right.high];
            }
            if (p.right.high == -1 && p.right.low != -1) {
                ref_[p.right.low] = p.left.low;
                side_[p.right.low] = -1;
                p.right.low = -1;
            }
            conflict_stack_.push_back(p_id);
        }

        if (lowpt_[e] < height_[u] && !conflict_stack_.empty()) {
            const auto& p = pairs_[conflict_stack_.back()];
            const int hl = p.left.high;
            const int hr = p.right.high;
            if (hl != -1 && (hr == -1 || lowpt_[hl] > lowpt_[hr])) {
                ref_[e] = hl;
            } else {
                ref_[e] = hr;
            }
        }
    }

    bool integrate_edge(int ei, int v, int e) {
        if (lowpt_[ei] >= height_[v]) {
            return true;
        }
        if (outgoing_[outgoing_begin_[v]] == ei) {
            if (e != -1) {
                lowpt_edge_[e] = lowpt_edge_[ei];
            }
        } else if (e != -1 && !add_constraints(ei, e)) {
            return false;
        }
        return true;
    }

    bool test() {
        pairs_.clear();
        pairs_.reserve(static_cast<std::size_t>(m_) + 1);
        ref_.assign(m_, -1);
        side_.assign(m_, 1);
        stack_bottom_.assign(m_, -1);
        lowpt_edge_.assign(m_, -1);
        conflict_stack_.clear();
        conflict_stack_.reserve(static_cast<std::size_t>(m_) + 1);

        std::vector<Frame> stack;
        stack.reserve(static_cast<std::size_t>(n_));
        for (int root : roots_) {
            stack.push_back({root, outgoing_begin_[root]});
            while (!stack.empty()) {
                Frame& f = stack.back();
                const int v = f.v;
                const int e = parent_edge_[v];
                if (f.idx < outgoing_begin_[v + 1]) {
                    const int ei = outgoing_[f.idx++];
                    stack_bottom_[ei] = top_pair();
                    const int w = head_[ei];
                    if (ei == parent_edge_[w]) {
                        stack.push_back({w, outgoing_begin_[w]});
                        continue;
                    }
                    lowpt_edge_[ei] = ei;
                    const int p = new_pair();
                    pairs_[p].right = {ei, ei};
                    conflict_stack_.push_back(p);
                    if (!integrate_edge(ei, v, e)) {
                        return false;
                    }
                } else {
                    if (e != -1) {
                        remove_back_edges(e);
                    }
                    stack.pop_back();
                    if (e != -1) {
                        const int pv = parent_vertex_[v];
                        if (!integrate_edge(e, pv, parent_edge_[pv])) {
                            return false;
                        }
                    }
                }
            }
            if (!conflict_stack_.empty()) {
                return false;
            }
        }
        return true;
    }

    int sign_edge(int start) {
        ++sign_stamp_;
        std::vector<int> stack;
        stack.push_back(start);
        while (!stack.empty()) {
            const int e = stack.back();
            stack.pop_back();
            if (ref_[e] != -1) {
                stack.push_back(e);
                const int r = ref_[e];
                stack.push_back(r);
                old_ref_[e] = r;
                old_ref_stamp_[e] = sign_stamp_;
                ref_[e] = -1;
            } else {
                if (old_ref_stamp_[e] == sign_stamp_) {
                    side_[e] *= side_[old_ref_[e]];
                }
            }
        }
        return side_[start];
    }

    void link_singleton(Dart d) {
        next_local_[d] = d;
        prev_local_[d] = d;
    }

    void link_after(Dart ref, Dart d) {
        const Dart nxt = next_local_[ref];
        next_local_[d] = nxt;
        prev_local_[d] = ref;
        next_local_[ref] = d;
        prev_local_[nxt] = d;
    }

    void link_before(Dart ref, Dart d) {
        link_after(prev_local_[ref], d);
    }

    void link_first(int v, Dart d) {
        if (first_local_[v] == kInvalidDart) {
            link_singleton(d);
            first_local_[v] = d;
        } else {
            link_before(first_local_[v], d);
            first_local_[v] = d;
        }
    }

    void build_embedding() {
        release_test_memory();
        old_ref_.assign(m_, -1);
        old_ref_stamp_.assign(m_, 0);
        sign_stamp_ = 0;
        for (int e = 0; e < m_; ++e) {
            nesting_[e] = sign_edge(e) * nesting_[e];
        }
        for (int v = 0; v < n_; ++v) {
            std::sort(outgoing_.begin() + outgoing_begin_[v],
                      outgoing_.begin() + outgoing_begin_[v + 1],
                      [&](int a, int b) {
                          return nesting_[a] != nesting_[b] ? nesting_[a] < nesting_[b]
                                                            : a < b;
                      });
        }

        next_local_.assign(static_cast<std::size_t>(2) * m_, kInvalidDart);
        prev_local_.assign(static_cast<std::size_t>(2) * m_, kInvalidDart);
        first_local_.assign(n_, kInvalidDart);

        for (int v = 0; v < n_; ++v) {
            Dart previous = kInvalidDart;
            for (int i = outgoing_begin_[v]; i < outgoing_begin_[v + 1]; ++i) {
                const int e = outgoing_[i];
                const Dart d = local_dart(e, v);
                if (previous == kInvalidDart) {
                    link_singleton(d);
                    first_local_[v] = d;
                } else {
                    link_after(previous, d);
                }
                previous = d;
            }
        }

        left_ref_.assign(n_, kInvalidDart);
        right_ref_.assign(n_, kInvalidDart);
        std::vector<Frame> stack;
        stack.reserve(static_cast<std::size_t>(n_));
        for (int root : roots_) {
            stack.push_back({root, outgoing_begin_[root]});
            while (!stack.empty()) {
                Frame& f = stack.back();
                const int v = f.v;
                if (f.idx < outgoing_begin_[v + 1]) {
                    const int e = outgoing_[f.idx++];
                    const int w = head_[e];
                    if (e == parent_edge_[w]) {
                        const Dart at_child = local_dart(e, w);
                        link_first(w, at_child);
                        const Dart at_parent = local_dart(e, v);
                        left_ref_[v] = at_parent;
                        right_ref_[v] = at_parent;
                        stack.push_back({w, outgoing_begin_[w]});
                    } else {
                        const Dart d = local_dart(e, w);
                        if (side_[e] == 1) {
                            if (right_ref_[w] != kInvalidDart) {
                                link_after(right_ref_[w], d);
                            } else {
                                link_first(w, d);
                            }
                        } else {
                            if (left_ref_[w] != kInvalidDart) {
                                link_before(left_ref_[w], d);
                            } else {
                                link_first(w, d);
                            }
                            left_ref_[w] = d;
                        }
                    }
                } else {
                    stack.pop_back();
                }
            }
        }
    }

    void release_test_memory() {
        std::vector<int>().swap(adjacency_begin_);
        std::vector<int>().swap(adjacency_);
        std::vector<int>().swap(height_);
        std::vector<int>().swap(parent_vertex_);
        std::vector<int>().swap(lowpt_);
        std::vector<int>().swap(lowpt2_);
        std::vector<int>().swap(tail_);
        std::vector<ConflictPair>().swap(pairs_);
        std::vector<int>().swap(stack_bottom_);
        std::vector<int>().swap(lowpt_edge_);
        std::vector<int>().swap(conflict_stack_);
    }

    int n_ = 0;
    int m_ = 0;
    std::vector<Vertex> edge_u_;
    std::vector<Vertex> edge_v_;
    bool planar_ = false;

    std::vector<int> adjacency_begin_;
    std::vector<int> adjacency_;
    std::vector<int> outgoing_begin_;
    std::vector<int> outgoing_;

    std::vector<int> height_;
    std::vector<int> parent_edge_;
    std::vector<int> parent_vertex_;
    std::vector<int> tail_;
    std::vector<int> head_;
    std::vector<int> lowpt_;
    std::vector<int> lowpt2_;
    std::vector<int> nesting_;
    std::vector<unsigned char> oriented_;
    std::vector<int> roots_;

    std::vector<ConflictPair> pairs_;
    std::vector<int> ref_;
    std::vector<int> old_ref_;
    std::vector<int> old_ref_stamp_;
    int sign_stamp_ = 0;
    std::vector<signed char> side_;
    std::vector<int> stack_bottom_;
    std::vector<int> lowpt_edge_;
    std::vector<int> conflict_stack_;

    std::vector<Dart> next_local_;
    std::vector<Dart> prev_local_;
    std::vector<Dart> first_local_;
    std::vector<Dart> left_ref_;
    std::vector<Dart> right_ref_;
};

class DSU {
public:
    explicit DSU(int n) : parent_(static_cast<std::size_t>(n)), rank_(static_cast<std::size_t>(n), 0) {
        std::iota(parent_.begin(), parent_.end(), 0);
    }

    int find(int x) {
        int root = x;
        while (parent_[root] != root) {
            root = parent_[root];
        }
        while (parent_[x] != x) {
            const int next = parent_[x];
            parent_[x] = root;
            x = next;
        }
        return root;
    }

    void unite(int a, int b) {
        a = find(a);
        b = find(b);
        if (a == b) {
            return;
        }
        if (rank_[a] < rank_[b]) {
            std::swap(a, b);
        }
        parent_[b] = a;
        if (rank_[a] == rank_[b]) {
            ++rank_[a];
        }
    }

private:
    std::vector<int> parent_;
    std::vector<unsigned char> rank_;
};

inline Vertex dart_tail(Dart d, const std::vector<InputEdge>& edges) {
    const EdgeId e = d >> 1;
    return (d & 1u) == 0 ? edges[e].u : edges[e].v;
}

PlanarEmbedding build_planar_embedding(Vertex n,
                                       const std::vector<InputEdge>& edges,
                                       const SimpleData& simple,
                                       const LRPlanarity& lr) {
    const EdgeId m = static_cast<EdgeId>(edges.size());
    PlanarEmbedding out;
    out.vertex_count = n;
    out.edge_count = m;

    DSU dsu(static_cast<int>(n));
    for (const auto& e : edges) {
        if (e.u != e.v) {
            dsu.unite(e.u, e.v);
        }
    }

    std::vector<Dart> next(static_cast<std::size_t>(2) * m, kInvalidDart);
    std::vector<Dart> prev(static_cast<std::size_t>(2) * m, kInvalidDart);
    out.rotation_first.assign(n, kInvalidDart);

    auto singleton = [&](Dart d) {
        next[d] = d;
        prev[d] = d;
    };
    auto insert_after = [&](Dart ref, Dart d) {
        const Dart nxt = next[ref];
        next[d] = nxt;
        prev[d] = ref;
        next[ref] = d;
        prev[nxt] = d;
    };
    auto insert_before = [&](Dart ref, Dart d) {
        insert_after(prev[ref], d);
    };
    auto insert_first = [&](Vertex v, Dart d) {
        if (out.rotation_first[v] == kInvalidDart) {
            singleton(d);
            out.rotation_first[v] = d;
        } else {
            insert_before(out.rotation_first[v], d);
            out.rotation_first[v] = d;
        }
    };

    // Seed the final rotation system with the simple embedding.  The local
    // half-edge ids are translated to original edge ids here.
    const auto& local_next = lr.next_local();
    const auto& local_first = lr.first_local();
    for (Vertex v = 0; v < n; ++v) {
        const Dart lf = local_first[v];
        if (lf == kInvalidDart) {
            continue;
        }
        Dart final_previous = kInvalidDart;
        Dart ld = lf;
        do {
            const EdgeId se = ld >> 1;
            const EdgeId p = simple.primary[se];
            const Dart d = (edges[p].u == v) ? static_cast<Dart>(2 * p)
                                              : static_cast<Dart>(2 * p + 1);
            if (out.rotation_first[v] == kInvalidDart) {
                singleton(d);
                out.rotation_first[v] = d;
            } else {
                insert_after(final_previous, d);
            }
            final_previous = d;
            ld = local_next[ld];
        } while (ld != lf);
    }

    // Extra parallel edges are inserted on opposite sides at the two
    // endpoints.  This splits the old edge into a chain of digon faces.
    for (EdgeId e = 0; e < m; ++e) {
        if (edges[e].u == edges[e].v) {
            continue;
        }
        const EdgeId se = simple.edge_to_simple[e];
        if (se == kInvalidEdge || simple.primary[se] == e) {
            continue;
        }
        const EdgeId p = simple.primary[se];
        const Dart ref_u = (edges[p].u == edges[e].u) ? static_cast<Dart>(2 * p)
                                                       : static_cast<Dart>(2 * p + 1);
        const Dart ref_v = (edges[p].u == edges[e].v) ? static_cast<Dart>(2 * p)
                                                       : static_cast<Dart>(2 * p + 1);
        insert_after(ref_u, static_cast<Dart>(2 * e));
        insert_before(ref_v, static_cast<Dart>(2 * e + 1));
    }

    // A loop occupies two consecutive darts.  It contributes one additional
    // face, independently of where its corner is placed.
    for (EdgeId e = 0; e < m; ++e) {
        if (edges[e].u != edges[e].v) {
            continue;
        }
        const Vertex v = edges[e].u;
        const Dart d0 = static_cast<Dart>(2 * e);
        const Dart d1 = static_cast<Dart>(2 * e + 1);
        insert_first(v, d0);
        insert_first(v, d1);
    }

    std::vector<Dart>().swap(prev);
    out.rotation_next = std::move(next);

    // Enumerate the cycles of next(twin(d)).
    const std::size_t dart_count = static_cast<std::size_t>(2) * m;
    std::vector<int> dart_face(dart_count, -1);
    std::vector<std::uint32_t> cycle_begin;
    std::vector<Dart> cycle_darts;
    std::vector<int> cycle_component;
    cycle_begin.reserve(static_cast<std::size_t>(m) + 1);
    cycle_darts.reserve(dart_count);
    cycle_begin.push_back(0);

    for (Dart start = 0; start < dart_count; ++start) {
        if (dart_face[start] != -1) {
            continue;
        }
        const int cid = static_cast<int>(cycle_begin.size()) - 1;
        const int comp = dsu.find(dart_tail(start, edges));
        Dart d = start;
        do {
            dart_face[d] = cid;
            cycle_darts.push_back(d);
            const Dart twin = d ^ 1u;
            d = out.rotation_next[twin];
            assert(d != kInvalidDart);
        } while (d != start);
        cycle_begin.push_back(static_cast<std::uint32_t>(cycle_darts.size()));
        cycle_component.push_back(comp);
    }

    int component_count = 0;
    if (n != 0) {
        for (Vertex v = 0; v < n; ++v) {
            if (dsu.find(v) == static_cast<int>(v)) {
                ++component_count;
            }
        }
    }
    out.component_count = static_cast<std::uint32_t>(component_count);

    const int cycle_count = static_cast<int>(cycle_component.size());
    std::vector<int> outer_cycle(static_cast<std::size_t>(n), -1);
    for (int c = 0; c < cycle_count; ++c) {
        const int comp = cycle_component[c];
        if (outer_cycle[comp] == -1) {
            outer_cycle[comp] = c;
        }
    }

    std::vector<int> cycle_global_face(static_cast<std::size_t>(cycle_count), -1);
    int next_face = 1;
    for (int c = 0; c < cycle_count; ++c) {
        const int comp = cycle_component[c];
        if (outer_cycle[comp] == c) {
            cycle_global_face[c] = 0;
        } else {
            cycle_global_face[c] = next_face++;
        }
    }
    out.face_count = n == 0 ? 0u : static_cast<std::uint32_t>(next_face);

    out.face_ring_begin.clear();
    out.ring_dart_begin.clear();
    out.ring_darts.clear();
    out.ring_isolated_vertex.clear();
    out.ring_dart_begin.push_back(0);
    out.face_ring_begin.push_back(0);

    auto add_ring = [&](int cycle) {
        const std::uint32_t b = cycle_begin[cycle];
        const std::uint32_t e = cycle_begin[cycle + 1];
        out.ring_darts.insert(out.ring_darts.end(), cycle_darts.begin() + b,
                              cycle_darts.begin() + e);
        out.ring_dart_begin.push_back(static_cast<std::uint32_t>(out.ring_darts.size()));
        out.ring_isolated_vertex.push_back(kInvalidVertex);
    };
    auto add_isolated_ring = [&](Vertex v) {
        out.ring_dart_begin.push_back(static_cast<std::uint32_t>(out.ring_darts.size()));
        out.ring_isolated_vertex.push_back(v);
    };

    // Global outer face: one outer boundary ring for every component.
    for (Vertex v = 0; v < n; ++v) {
        if (dsu.find(v) != static_cast<int>(v)) {
            continue;
        }
        if (outer_cycle[v] != -1) {
            add_ring(outer_cycle[v]);
        } else {
            add_isolated_ring(v);
        }
    }
    if (n != 0) {
        out.face_ring_begin.push_back(
            static_cast<std::uint32_t>(out.ring_isolated_vertex.size()));
    }

    for (int c = 0; c < cycle_count; ++c) {
        if (cycle_global_face[c] == 0) {
            continue;
        }
        add_ring(c);
        out.face_ring_begin.push_back(static_cast<std::uint32_t>(out.ring_isolated_vertex.size()));
    }

    out.edge_face_left.assign(m, 0);
    out.edge_face_right.assign(m, 0);
    for (EdgeId e = 0; e < m; ++e) {
        out.edge_face_left[e] = static_cast<std::uint32_t>(
            cycle_global_face[dart_face[static_cast<Dart>(2 * e)]]);
        out.edge_face_right[e] = static_cast<std::uint32_t>(
            cycle_global_face[dart_face[static_cast<Dart>(2 * e + 1)]]);
    }

    return out;
}

class EdgeChain {
public:
    EdgeChain() = default;
    EdgeChain(const EdgeChain&) = default;
    EdgeChain& operator=(const EdgeChain&) = default;
    EdgeChain(EdgeChain&&) noexcept = default;
    EdgeChain& operator=(EdgeChain&&) noexcept = default;

    [[nodiscard]] bool empty() const { return first_ == kInvalidEdge; }
    [[nodiscard]] std::size_t size() const {
        return first_ == kInvalidEdge ? 0 : 1 + extra_.size();
    }
    [[nodiscard]] EdgeId front() const { return first_; }

    void push_back(EdgeId e) {
        if (first_ == kInvalidEdge) {
            first_ = e;
        } else {
            extra_.push_back(e);
        }
    }

    void append(EdgeChain&& other) {
        if (other.first_ == kInvalidEdge) {
            return;
        }
        if (first_ == kInvalidEdge) {
            first_ = other.first_;
        } else {
            extra_.push_back(other.first_);
        }
        extra_.insert(extra_.end(), other.extra_.begin(), other.extra_.end());
        other.first_ = kInvalidEdge;
        other.extra_.clear();
    }

    [[nodiscard]] std::vector<EdgeId> to_vector() const {
        std::vector<EdgeId> out;
        out.reserve(size());
        if (first_ != kInvalidEdge) {
            out.push_back(first_);
            out.insert(out.end(), extra_.begin(), extra_.end());
        }
        return out;
    }

    void append_to(std::vector<EdgeId>& out) const {
        if (first_ != kInvalidEdge) {
            out.push_back(first_);
            out.insert(out.end(), extra_.begin(), extra_.end());
        }
    }

private:
    EdgeId first_ = kInvalidEdge;
    std::vector<EdgeId> extra_;
};

struct WorkEdge {
    Vertex a = 0;
    Vertex b = 0;
    EdgeChain chain;
};

struct WorkGraph {
    std::vector<WorkEdge> edges;
};

class CertificateExtractor {
public:
    CertificateExtractor(Vertex n, SimpleData simple)
        : n_(n),
          simple_(std::move(simple)),
          adjacency_(n),
          local_stamp_(n, 0),
          local_id_(n, kInvalidVertex) {}

    KuratowskiCertificate extract() {
        WorkGraph core;
        core.edges.reserve(simple_.u.size());
        for (std::size_t i = 0; i < simple_.u.size(); ++i) {
            WorkEdge e;
            e.a = simple_.u[i];
            e.b = simple_.v[i];
            e.chain.push_back(simple_.primary[i]);
            core.edges.push_back(std::move(e));
        }
        simple_ = {};
        core = minimize(std::move(core));
        KuratowskiCertificate cert;
        if (!classify(core, cert)) {
            // This path is only a guard against an unexpectedly degenerate
            // reduction.  A final one-edge pass is cheap once the core is a
            // genuine subdivision.
            core = final_edge_pass(std::move(core));
            classify(core, cert);
        }
        return cert;
    }

private:
    WorkGraph simplify(WorkGraph g) {
        for (Vertex v : touched_) {
            std::vector<int>().swap(adjacency_[v]);
        }
        touched_.clear();

        std::vector<unsigned char> edge_alive(g.edges.size(), 1);
        for (std::size_t i = 0; i < g.edges.size(); ++i) {
            if (g.edges[i].a == g.edges[i].b) {
                edge_alive[i] = 0;
            }
        }

        std::vector<int> live;
        live.reserve(g.edges.size());
        for (std::size_t i = 0; i < g.edges.size(); ++i) {
            if (edge_alive[i]) {
                live.push_back(static_cast<int>(i));
            }
        }
        std::sort(live.begin(), live.end(), [&](int a, int b) {
            const auto ka = edge_key(g.edges[a].a, g.edges[a].b);
            const auto kb = edge_key(g.edges[b].a, g.edges[b].b);
            return ka != kb ? ka < kb : a < b;
        });
        for (std::size_t i = 1; i < live.size(); ++i) {
            const auto& prev = g.edges[live[i - 1]];
            const auto& cur = g.edges[live[i]];
            if (edge_key(prev.a, prev.b) == edge_key(cur.a, cur.b)) {
                edge_alive[live[i]] = 0;
            }
        }

        std::vector<unsigned char> vertex_alive(n_, 0);
        std::vector<int> degree(n_, 0);
        std::vector<int> queue;
        queue.reserve(g.edges.size());

        auto add_adj = [&](Vertex v, int e) {
            if (adjacency_[v].empty()) {
                touched_.push_back(v);
            }
            adjacency_[v].push_back(e);
        };

        for (std::size_t i = 0; i < g.edges.size(); ++i) {
            if (!edge_alive[i]) {
                continue;
            }
            const Vertex a = g.edges[i].a;
            const Vertex b = g.edges[i].b;
            vertex_alive[a] = 1;
            vertex_alive[b] = 1;
            ++degree[a];
            ++degree[b];
            add_adj(a, static_cast<int>(i));
            add_adj(b, static_cast<int>(i));
        }
        for (Vertex v : touched_) {
            if (degree[v] < 2) {
                queue.push_back(v);
            } else if (degree[v] == 2) {
                queue.push_back(v);
            }
        }

        auto remove_edge = [&](int e) {
            if (!edge_alive[e]) {
                return;
            }
            edge_alive[e] = 0;
            const Vertex a = g.edges[e].a;
            const Vertex b = g.edges[e].b;
            if (vertex_alive[a]) {
                --degree[a];
                if (degree[a] <= 2) {
                    queue.push_back(a);
                }
            }
            if (vertex_alive[b]) {
                --degree[b];
                if (degree[b] <= 2) {
                    queue.push_back(b);
                }
            }
        };

        std::size_t qhead = 0;
        while (qhead < queue.size()) {
            const Vertex v = queue[qhead++];
            if (!vertex_alive[v]) {
                continue;
            }
            if (degree[v] < 2) {
                vertex_alive[v] = 0;
                for (int e : adjacency_[v]) {
                    if (edge_alive[e]) {
                        remove_edge(e);
                    }
                }
                degree[v] = 0;
                continue;
            }
            if (degree[v] != 2) {
                continue;
            }

            std::array<int, 2> incident{-1, -1};
            int found = 0;
            for (int e : adjacency_[v]) {
                if (edge_alive[e]) {
                    if (found < 2) {
                        incident[found] = e;
                    }
                    ++found;
                }
            }
            if (found != 2) {
                continue;
            }
            const int e1 = incident[0];
            const int e2 = incident[1];
            const Vertex u = other_endpoint(g.edges[e1], v);
            const Vertex w = other_endpoint(g.edges[e2], v);

            if (u == w) {
                vertex_alive[v] = 0;
                degree[v] = 0;
                remove_edge(e1);
                remove_edge(e2);
                continue;
            }

            EdgeChain merged;
            auto& c1 = g.edges[e1].chain;
            auto& c2 = g.edges[e2].chain;
            if (c1.size() < c2.size()) {
                merged = std::move(c2);
                merged.append(std::move(c1));
            } else {
                merged = std::move(c1);
                merged.append(std::move(c2));
            }

            vertex_alive[v] = 0;
            degree[v] = 0;
            remove_edge(e1);
            remove_edge(e2);

            WorkEdge ne;
            ne.a = u;
            ne.b = w;
            ne.chain = std::move(merged);
            const int ne_id = static_cast<int>(g.edges.size());
            g.edges.push_back(std::move(ne));
            edge_alive.push_back(1);
            add_adj(u, ne_id);
            add_adj(w, ne_id);
            ++degree[u];
            ++degree[w];
            if (vertex_alive[u]) {
                queue.push_back(u);
            }
            if (vertex_alive[w]) {
                queue.push_back(w);
            }
        }

        WorkGraph out;
        out.edges.reserve(g.edges.size());
        for (std::size_t i = 0; i < g.edges.size(); ++i) {
            if (!edge_alive[i]) {
                continue;
            }
            const auto& e = g.edges[i];
            if (vertex_alive[e.a] && vertex_alive[e.b]) {
                out.edges.push_back(std::move(g.edges[i]));
            }
        }
        std::sort(out.edges.begin(), out.edges.end(), [](const WorkEdge& a, const WorkEdge& b) {
            const auto ka = edge_key(a.a, a.b);
            const auto kb = edge_key(b.a, b.b);
            return ka != kb ? ka < kb : a.chain.front() < b.chain.front();
        });
        out.edges.erase(std::unique(out.edges.begin(), out.edges.end(),
                                    [](const WorkEdge& a, const WorkEdge& b) {
                                        return edge_key(a.a, a.b) == edge_key(b.a, b.b);
                                    }),
                        out.edges.end());
        for (Vertex v : touched_) {
            std::vector<int>().swap(adjacency_[v]);
        }
        touched_.clear();
        return out;
    }

    static Vertex other_endpoint(const WorkEdge& e, Vertex v) {
        return e.a == v ? e.b : e.a;
    }

    bool nonplanar_subset(const WorkGraph& g, const std::vector<int>& indices) {
        if (indices.size() < 9) {
            return false;
        }
        ++stamp_;
        std::vector<std::pair<Vertex, Vertex>> pairs;
        pairs.reserve(indices.size());
        std::vector<Vertex> vertices;
        vertices.reserve(indices.size() * 2);

        auto local_id = [&](Vertex v) -> Vertex {
            if (local_stamp_[v] != stamp_) {
                local_stamp_[v] = stamp_;
                local_id_[v] = static_cast<Vertex>(vertices.size());
                vertices.push_back(v);
            }
            return local_id_[v];
        };

        for (int i : indices) {
            const auto& e = g.edges[i];
            const Vertex a = local_id(e.a);
            const Vertex b = local_id(e.b);
            pairs.push_back(a < b ? std::pair<Vertex, Vertex>{a, b}
                                  : std::pair<Vertex, Vertex>{b, a});
        }

        const Vertex local_n = static_cast<Vertex>(vertices.size());
        std::sort(pairs.begin(), pairs.end());
        pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());
        if (local_n <= 2 || pairs.size() < 9) {
            return false;
        }
        if (static_cast<std::int64_t>(pairs.size()) >
            3LL * static_cast<std::int64_t>(local_n) - 6) {
            return true;
        }
        std::vector<Vertex> local_u;
        std::vector<Vertex> local_v;
        local_u.reserve(pairs.size());
        local_v.reserve(pairs.size());
        for (const auto& p : pairs) {
            local_u.push_back(p.first);
            local_v.push_back(p.second);
        }
        LRPlanarity lr(local_n, local_u, local_v);
        return !lr.run(false);
    }

    WorkGraph take_subset(WorkGraph&& g, const std::vector<int>& indices) {
        WorkGraph out;
        out.edges.reserve(indices.size());
        for (int i : indices) {
            out.edges.push_back(std::move(g.edges[i]));
        }
        return out;
    }

    WorkGraph final_edge_pass(WorkGraph g) {
        bool changed = true;
        while (changed) {
            changed = false;
            for (std::size_t i = 0; i < g.edges.size(); ++i) {
                std::vector<int> candidate;
                candidate.reserve(g.edges.size() - 1);
                for (std::size_t j = 0; j < g.edges.size(); ++j) {
                    if (j != i) {
                        candidate.push_back(static_cast<int>(j));
                    }
                }
                if (nonplanar_subset(g, candidate)) {
                    g = take_subset(std::move(g), candidate);
                    changed = true;
                    break;
                }
            }
        }
        return simplify(std::move(g));
    }

    WorkGraph minimize(WorkGraph g) {
        g = simplify(std::move(g));
        if (g.edges.empty()) {
            return g;
        }
        KuratowskiCertificate probe;
        if (g.edges.size() <= 10 && classify(g, probe)) {
            return g;
        }

        std::vector<int> all(g.edges.size());
        std::iota(all.begin(), all.end(), 0);
        std::vector<int> background;
        std::vector<int> witness;
        quickxplain(g, background, all, witness);
        std::sort(witness.begin(), witness.end());
        witness.erase(std::unique(witness.begin(), witness.end()), witness.end());
        g = simplify(take_subset(std::move(g), witness));

        probe = {};
        if (!classify(g, probe)) {
            g = final_edge_pass(std::move(g));
        }
        return g;
    }

    void quickxplain(const WorkGraph& g, const std::vector<int>& background,
                     const std::vector<int>& candidates, std::vector<int>& out) {
        if (candidates.empty()) {
            return;
        }
        if (candidates.size() == 1) {
            out.push_back(candidates.front());
            return;
        }
        const std::size_t mid = candidates.size() / 2;
        std::vector<int> left(candidates.begin(), candidates.begin() + mid);
        std::vector<int> right(candidates.begin() + mid, candidates.end());

        std::vector<int> with_left;
        with_left.reserve(background.size() + left.size());
        with_left.insert(with_left.end(), background.begin(), background.end());
        with_left.insert(with_left.end(), left.begin(), left.end());
        if (nonplanar_subset(g, with_left)) {
            quickxplain(g, background, left, out);
            return;
        }

        std::vector<int> with_right;
        with_right.reserve(background.size() + right.size());
        with_right.insert(with_right.end(), background.begin(), background.end());
        with_right.insert(with_right.end(), right.begin(), right.end());
        if (nonplanar_subset(g, with_right)) {
            quickxplain(g, background, right, out);
            return;
        }

        std::vector<int> first_background;
        first_background.reserve(background.size() + right.size());
        first_background.insert(first_background.end(), background.begin(), background.end());
        first_background.insert(first_background.end(), right.begin(), right.end());
        std::vector<int> first;
        quickxplain(g, first_background, left, first);

        std::vector<int> second_background;
        second_background.reserve(background.size() + first.size());
        second_background.insert(second_background.end(), background.begin(), background.end());
        second_background.insert(second_background.end(), first.begin(), first.end());
        std::vector<int> second;
        quickxplain(g, second_background, right, second);

        out.insert(out.end(), first.begin(), first.end());
        out.insert(out.end(), second.begin(), second.end());
    }

    bool classify(const WorkGraph& g, KuratowskiCertificate& cert) {
        cert = {};
        if (g.edges.empty()) {
            return false;
        }
        std::vector<int> order(g.edges.size());
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            const auto ka = edge_key(g.edges[a].a, g.edges[a].b);
            const auto kb = edge_key(g.edges[b].a, g.edges[b].b);
            return ka != kb ? ka < kb : a < b;
        });
        for (std::size_t i = 1; i < order.size(); ++i) {
            if (edge_key(g.edges[order[i - 1]].a, g.edges[order[i - 1]].b) ==
                edge_key(g.edges[order[i]].a, g.edges[order[i]].b)) {
                return false;
            }
        }

        std::vector<Vertex> vertices;
        for (const auto& e : g.edges) {
            vertices.push_back(e.a);
            vertices.push_back(e.b);
        }
        std::sort(vertices.begin(), vertices.end());
        vertices.erase(std::unique(vertices.begin(), vertices.end()), vertices.end());

        const std::size_t vertex_count = vertices.size();
        const std::size_t edge_count = g.edges.size();
        const bool k5_shape = vertex_count == 5 && edge_count == 10;
        const bool k33_shape = vertex_count == 6 && edge_count == 9;
        if (!k5_shape && !k33_shape) {
            return false;
        }

        std::vector<int> degree(vertex_count, 0);
        std::vector<std::vector<int>> adj(vertex_count);
        for (std::size_t i = 0; i < edge_count; ++i) {
            const int a = static_cast<int>(
                std::lower_bound(vertices.begin(), vertices.end(), g.edges[i].a) -
                vertices.begin());
            const int b = static_cast<int>(
                std::lower_bound(vertices.begin(), vertices.end(), g.edges[i].b) -
                vertices.begin());
            ++degree[a];
            ++degree[b];
            adj[a].push_back(b);
            adj[b].push_back(a);
        }

        if (k5_shape) {
            if (std::any_of(degree.begin(), degree.end(), [](int d) { return d != 4; })) {
                return false;
            }
            cert.kind = CertificateKind::K5;
            cert.core_vertices = vertices;
            cert.side_a = vertices;
        } else {
            if (std::any_of(degree.begin(), degree.end(), [](int d) { return d != 3; })) {
                return false;
            }
            std::vector<int> color(vertex_count, -1);
            color[0] = 0;
            std::vector<int> queue{0};
            for (std::size_t qi = 0; qi < queue.size(); ++qi) {
                const int v = queue[qi];
                for (int w : adj[v]) {
                    if (color[w] == -1) {
                        color[w] = color[v] ^ 1;
                        queue.push_back(w);
                    } else if (color[w] == color[v]) {
                        return false;
                    }
                }
            }
            cert.kind = CertificateKind::K33;
            cert.core_vertices = vertices;
            for (std::size_t i = 0; i < vertices.size(); ++i) {
                if (color[i] == 0) {
                    cert.side_a.push_back(vertices[i]);
                } else {
                    cert.side_b.push_back(vertices[i]);
                }
            }
            if (cert.side_a.size() != 3 || cert.side_b.size() != 3) {
                return false;
            }
        }

        cert.paths.reserve(g.edges.size());
        for (const auto& e : g.edges) {
            CertificatePath path;
            path.a = e.a;
            path.b = e.b;
            path.edges = e.chain.to_vector();
            e.chain.append_to(cert.edge_ids);
            cert.paths.push_back(std::move(path));
        }
        std::sort(cert.edge_ids.begin(), cert.edge_ids.end());
        cert.edge_ids.erase(std::unique(cert.edge_ids.begin(), cert.edge_ids.end()),
                            cert.edge_ids.end());
        return true;
    }

    Vertex n_;
    SimpleData simple_;
    std::vector<std::vector<int>> adjacency_;
    std::vector<Vertex> touched_;
    std::vector<int> local_stamp_;
    std::vector<Vertex> local_id_;
    int stamp_ = 0;
};

}  // namespace

bool is_planar(Vertex vertex_count, const std::vector<InputEdge>& edges) {
    const SimpleData simple = build_simple_graph(vertex_count, edges);
    LRPlanarity lr(vertex_count, simple.u, simple.v);
    return lr.run(false);
}

Result analyze(Vertex vertex_count, const std::vector<InputEdge>& edges,
               bool build_certificate) {
    Result result;
    SimpleData simple = build_simple_graph(vertex_count, edges);
    {
        LRPlanarity lr(vertex_count, simple.u, simple.v);
        if (lr.run(true)) {
            result.planar = true;
            result.embedding = build_planar_embedding(vertex_count, edges, simple, lr);
        }
    }
    if (!result.planar && build_certificate) {
        CertificateExtractor extractor(vertex_count, std::move(simple));
        result.certificate = extractor.extract();
    }
    return result;
}

}  // namespace planar
