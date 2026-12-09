#include "mincut/mincut.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <numeric>
#include <ostream>
#include <queue>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace mincut {
namespace {

using u128 = unsigned __int128;

constexpr int kInfinityHeight = std::numeric_limits<int>::max() / 4;

std::string u128_to_string(u128 value) {
    if (value == 0) {
        return "0";
    }
    std::string digits;
    while (value != 0) {
        digits.push_back(static_cast<char>('0' + static_cast<int>(value % 10)));
        value /= 10;
    }
    std::reverse(digits.begin(), digits.end());
    return digits;
}

template <typename Cap>
bool cap_is_zero(const Cap& value) {
    return value == Cap(0);
}

template <>
bool cap_is_zero<long double>(const long double& value) {
    return value == 0.0L;
}

struct EdgeRecord {
    vertex_id u = 0;
    vertex_id v = 0;
    bool integer_capacity = true;
    std::uint64_t integer_value = 0;
    long double floating_value = 0;
};

struct DisjointSet {
    std::vector<int> parent;
    std::vector<int> rank;

    explicit DisjointSet(int n = 0) : parent(n), rank(n, 0) {
        std::iota(parent.begin(), parent.end(), 0);
    }

    int find(int x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    }

    void unite(int a, int b) {
        a = find(a);
        b = find(b);
        if (a == b) {
            return;
        }
        if (rank[a] < rank[b]) {
            std::swap(a, b);
        }
        parent[b] = a;
        if (rank[a] == rank[b]) {
            ++rank[a];
        }
    }
};

/**
 * Highest-label push-relabel network for an undirected graph.  Every
 * undirected edge is represented by a pair of antiparallel arcs whose
 * initial residual capacities both equal the edge capacity.  That pair is
 * the standard residual representation of an undirected edge.
 */
template <typename Cap>
class FlowNetwork {
public:
    struct Result {
        Cap value{};
        std::vector<std::uint8_t> source_side;
    };

    FlowNetwork(int n,
                const std::vector<int>& edge_u,
                const std::vector<int>& edge_v,
                const std::vector<Cap>& edge_capacity)
        : n_(n),
          to_(edge_u.size() * 2),
          base_(edge_u.size() * 2),
          cap_(edge_u.size() * 2),
          touched_generation_(edge_u.size() * 2, 0),
          adjacency_(n + 1, 0),
          arcs_(edge_u.size() * 2),
          height_(n, 0),
          current_(n, 0),
          excess_(n, Cap(0)),
          active_(n, 0),
          bucket_next_(n, -1),
          bucket_head_(2 * n + 3, -1),
          count_(2 * n + 3, 0),
          source_side_(n, 0),
          bfs_seen_(n, 0),
          bfs_generation_(0),
          source_node_(-1),
          sink_node_(-1) {
        if (edge_u.size() != edge_v.size() ||
            edge_u.size() != edge_capacity.size()) {
            throw std::invalid_argument("mincut: malformed edge arrays");
        }

        const std::size_t m = edge_u.size();
        for (std::size_t i = 0; i < m; ++i) {
            const int a = edge_u[i];
            const int b = edge_v[i];
            if (a < 0 || a >= n_ || b < 0 || b >= n_ || a == b) {
                throw std::invalid_argument("mincut: malformed local edge");
            }
            const std::uint32_t arc = static_cast<std::uint32_t>(2 * i);
            to_[arc] = static_cast<std::uint32_t>(b);
            to_[arc + 1] = static_cast<std::uint32_t>(a);
            base_[arc] = edge_capacity[i];
            base_[arc + 1] = edge_capacity[i];
            ++adjacency_[a + 1];
            ++adjacency_[b + 1];
        }
        for (int v = 0; v < n_; ++v) {
            adjacency_[v + 1] += adjacency_[v];
        }

        std::vector<std::uint32_t> cursor(adjacency_.begin(),
                                          adjacency_.end() - 1);
        for (std::size_t i = 0; i < m; ++i) {
            const int a = edge_u[i];
            const int b = edge_v[i];
            const std::uint32_t arc = static_cast<std::uint32_t>(2 * i);
            arcs_[cursor[a]++] = arc;
            arcs_[cursor[b]++] = arc + 1;
        }
        cap_ = base_;
        touched_.reserve(2 * m);
        bucket_touched_.reserve(n);
    }

    Result run(int source, int sink) {
        if (source == sink) {
            throw std::invalid_argument(
                "mincut: source and sink must be different");
        }
        if (source < 0 || source >= n_ || sink < 0 || sink >= n_) {
            throw std::out_of_range("mincut: max-flow endpoint out of range");
        }
        begin_flow();
        reset_state();
        source_node_ = source;
        sink_node_ = sink;

        global_relabel(sink, source);

        height_[source] = n_;
        if (count_[n_]++ == 0) {
            // no bucket action needed here
        }

        int highest = -1;
        for (std::uint32_t p = adjacency_[source]; p < adjacency_[source + 1];
             ++p) {
            const std::uint32_t arc = arcs_[p];
            if (cap_is_zero(cap_[arc])) {
                continue;
            }
            const int v = static_cast<int>(to_[arc]);
            const Cap amount = cap_[arc];
            set_cap(arc ^ 1u, cap_[arc ^ 1u] + amount);
            set_cap(arc, Cap(0));
            excess_[v] += amount;
            mark_active(v, sink, highest);
        }

        // The source's preflow is accounted for by its excess.  It is never
        // inserted into an active bucket.
        while (highest >= 0) {
            if (bucket_head_[highest] < 0) {
                --highest;
                continue;
            }
            const int u = bucket_head_[highest];
            bucket_head_[highest] = bucket_next_[u];
            bucket_next_[u] = -1;
            active_[u] = 0;
            if (excess_[u] > Cap(0) && u != source && u != sink) {
                discharge(u, sink, highest);
            }
        }

        Result result;
        result.value = excess_[sink] > Cap(0) ? excess_[sink] : Cap(0);
        result.source_side.assign(n_, 0);
        residual_reachable(source, result.source_side);
        return result;
    }

private:
    int n_;
    std::vector<std::uint32_t> to_;
    std::vector<Cap> base_;
    std::vector<Cap> cap_;
    std::vector<std::uint32_t> touched_;
    std::vector<std::uint32_t> touched_generation_;
    std::uint32_t generation_ = 0;

    std::vector<std::uint32_t> adjacency_;
    std::vector<std::uint32_t> arcs_;

    std::vector<int> height_;
    std::vector<std::uint32_t> current_;
    std::vector<Cap> excess_;
    std::vector<std::uint8_t> active_;
    std::vector<int> bucket_next_;
    std::vector<int> bucket_head_;
    std::vector<int> count_;
    std::vector<std::uint8_t> source_side_;
    std::vector<std::uint32_t> bfs_seen_;
    std::uint32_t bfs_generation_;
    int source_node_;
    int sink_node_;
    std::vector<int> bucket_touched_;

    void begin_flow() {
        for (const std::uint32_t id : touched_) {
            cap_[id] = base_[id];
        }
        touched_.clear();
        ++generation_;
        if (generation_ == 0) {
            cap_ = base_;
            std::fill(touched_generation_.begin(),
                      touched_generation_.end(),
                      static_cast<std::uint32_t>(0));
            generation_ = 1;
        }
    }

    void reset_state() {
        for (int u = 0; u < n_; ++u) {
            height_[u] = 0;
            current_[u] = adjacency_[u];
            excess_[u] = Cap(0);
            active_[u] = 0;
            bucket_next_[u] = -1;
        }
        for (int u : bucket_touched_) {
            bucket_head_[u] = -1;
        }
        bucket_touched_.clear();
        std::fill(count_.begin(), count_.end(), 0);
        std::fill(source_side_.begin(), source_side_.end(), 0);
    }

    void global_relabel(int sink, int source) {
        std::fill(height_.begin(), height_.end(), -1);
        height_[sink] = 0;

        ++bfs_generation_;
        if (bfs_generation_ == 0) {
            std::fill(bfs_seen_.begin(), bfs_seen_.end(), 0);
            bfs_generation_ = 1;
        }
        const std::uint32_t gen = bfs_generation_;
        bfs_seen_[sink] = gen;

        std::vector<int> queue;
        queue.reserve(n_);
        queue.push_back(sink);
        for (std::size_t head = 0; head < queue.size(); ++head) {
            const int v = queue[head];
            const int next_height = height_[v] + 1;
            for (std::uint32_t p = adjacency_[v]; p < adjacency_[v + 1]; ++p) {
                const std::uint32_t arc = arcs_[p];
                const int u = static_cast<int>(to_[arc]);
                if (height_[u] >= 0 || bfs_seen_[u] == gen) {
                    continue;
                }
                if (cap_is_zero(cap_[arc ^ 1u])) {
                    continue;
                }
                height_[u] = next_height;
                bfs_seen_[u] = gen;
                queue.push_back(u);
            }
        }
        for (int u = 0; u < n_; ++u) {
            if (height_[u] < 0) {
                height_[u] = n_ + 1;
            }
            ++count_[height_[u]];
            current_[u] = adjacency_[u];
            if (u == source) {
                --count_[height_[u]];
                height_[u] = n_;
                ++count_[n_];
            }
        }
    }

    inline void mark_touched(std::uint32_t arc) {
        if (touched_generation_[arc] != generation_) {
            touched_generation_[arc] = generation_;
            touched_.push_back(arc);
        }
    }

    inline void set_cap(std::uint32_t arc, const Cap& value) {
        mark_touched(arc);
        cap_[arc] = value;
    }

    inline void mark_active(int v, int sink, int& highest) {
        if (v == sink || v == source_node_ || v < 0 || active_[v] ||
            excess_[v] <= Cap(0)) {
            return;
        }
        active_[v] = 1;
        const int h = height_[v];
        assert(h >= 0 && h < static_cast<int>(bucket_head_.size()));
        bucket_next_[v] = bucket_head_[h];
        if (bucket_head_[h] < 0) {
            bucket_touched_.push_back(h);
        }
        bucket_head_[h] = v;
        if (h > highest) {
            highest = h;
        }
    }

    void relabel(int u) {
        const int old_height = height_[u];
        int new_height = kInfinityHeight;
        for (std::uint32_t p = adjacency_[u]; p < adjacency_[u + 1]; ++p) {
            const std::uint32_t arc = arcs_[p];
            if (cap_is_zero(cap_[arc])) {
                continue;
            }
            const int v = static_cast<int>(to_[arc]);
            if (height_[v] < new_height) {
                new_height = height_[v];
            }
        }
        if (new_height != kInfinityHeight) {
            ++new_height;
        } else {
            new_height = 2 * n_ + 2;
        }
        if (new_height <= old_height) {
            new_height = old_height + 1;
        }
        if (new_height >= static_cast<int>(count_.size())) {
            new_height = static_cast<int>(count_.size()) - 1;
        }
        if (count_[old_height] > 0) {
            --count_[old_height];
        }
        ++count_[new_height];
        height_[u] = new_height;
    }

    void discharge(int u, int sink, int& highest) {
        assert(u >= 0 && u < n_);
        std::uint32_t p = current_[u];
        while (excess_[u] > Cap(0)) {
            if (p >= adjacency_[u + 1]) {
                relabel(u);
                p = adjacency_[u];
                current_[u] = p;
                continue;
            }
            const std::uint32_t arc = arcs_[p];
            assert(arc < cap_.size());
            if (cap_is_zero(cap_[arc])) {
                ++p;
                current_[u] = p;
                continue;
            }
            const int v = static_cast<int>(to_[arc]);
            if (height_[u] == height_[v] + 1) {
                Cap amount = excess_[u];
                if (cap_[arc] < amount) {
                    amount = cap_[arc];
                }
                set_cap(arc, cap_[arc] - amount);
                set_cap(arc ^ 1u, cap_[arc ^ 1u] + amount);
                excess_[u] -= amount;
                excess_[v] += amount;
                mark_active(v, sink, highest);
                if (excess_[u] <= Cap(0)) {
                    break;
                }
            } else {
                ++p;
                current_[u] = p;
            }
        }
        if (excess_[u] > Cap(0)) {
            mark_active(u, sink, highest);
        }
    }

    void residual_reachable(int source, std::vector<std::uint8_t>& reached) {
        ++bfs_generation_;
        if (bfs_generation_ == 0) {
            std::fill(bfs_seen_.begin(), bfs_seen_.end(), 0);
            bfs_generation_ = 1;
        }
        const std::uint32_t gen = bfs_generation_;
        std::vector<int> stack;
        stack.reserve(n_);
        stack.push_back(source);
        bfs_seen_[source] = gen;
        while (!stack.empty()) {
            const int v = stack.back();
            stack.pop_back();
            assert(v >= 0 && v < n_);
            assert(static_cast<std::size_t>(v) < reached.size());
            reached[v] = 1;
            for (std::uint32_t p = adjacency_[v]; p < adjacency_[v + 1]; ++p) {
                assert(p < arcs_.size());
                const std::uint32_t arc = arcs_[p];
                assert(arc < cap_.size());
                if (cap_is_zero(cap_[arc])) {
                    continue;
                }
                const int u = static_cast<int>(to_[arc]);
                assert(u >= 0 && u < n_);
                if (bfs_seen_[u] == gen) {
                    continue;
                }
                bfs_seen_[u] = gen;
                stack.push_back(u);
            }
        }
    }
};

struct ComponentBase {
    virtual ~ComponentBase() = default;

    virtual int size() const noexcept = 0;
    virtual const std::vector<int>& global_vertices() const noexcept = 0;
    virtual CutValue path_min_value(int u, int v) const = 0;
    virtual int path_min_edge(int u, int v) const = 0;
    virtual int global_min_edge() const = 0;
    virtual CutValue edge_value(int edge) const = 0;

    virtual void collect_cut(int tree_edge,
                             int preferred_side_vertex,
                             bool orient_preferred_vertex_to_zero,
                             std::vector<std::uint8_t>& partition,
                             CutValue& value,
                             std::vector<CutEdge>& cut_edges) const = 0;
};

template <typename Cap>
class Component final : public ComponentBase {
public:
    Component(int size,
              std::vector<int> global_vertices,
              std::vector<int> edge_u,
              std::vector<int> edge_v,
              std::vector<Cap> edge_capacity)
        : c_(size),
          global_vertices_(std::move(global_vertices)),
          edge_u_(std::move(edge_u)),
          edge_v_(std::move(edge_v)),
          edge_capacity_(std::move(edge_capacity)),
          local_adjacency_(c_) {
        if (static_cast<int>(global_vertices_.size()) != c_ ||
            edge_u_.size() != edge_v_.size() ||
            edge_u_.size() != edge_capacity_.size()) {
            throw std::invalid_argument("mincut: malformed component");
        }
        for (std::size_t i = 0; i < edge_u_.size(); ++i) {
            local_adjacency_[edge_u_[i]].push_back(static_cast<int>(i));
            local_adjacency_[edge_v_[i]].push_back(static_cast<int>(i));
        }
    }

    void build_tree() {
        if (c_ <= 1) {
            parent_position_.assign(c_, 0);
            tree_weight_.assign(c_, Cap(0));
            build_lifting();
            return;
        }

        order_ = spanning_dfs_order();
        parent_position_.assign(c_, 0);
        tree_weight_.assign(c_, Cap(0));

        FlowNetwork<Cap> flow(c_, edge_u_, edge_v_, edge_capacity_);
        std::vector<std::uint8_t> in_source(c_, 0);

        for (int s = 1; s < c_; ++s) {
            const int t = parent_position_[s];
            const int source_vertex = order_[s];
            const int sink_vertex = order_[t];
            const auto result = flow.run(source_vertex, sink_vertex);
            tree_weight_[s] = result.value;
            in_source = result.source_side;
            if (std::getenv("MINCUT_DEBUG") != nullptr) {
                Cap crossing = Cap(0);
                for (std::size_t e = 0; e < edge_u_.size(); ++e) {
                    if (in_source[edge_u_[e]] != in_source[edge_v_[e]]) {
                        crossing += edge_capacity_[e];
                    }
                }
                if (crossing != result.value) {
                    std::fprintf(stderr,
                                 "cut/value mismatch flow=%llu crossing=%llu\n",
                                 static_cast<unsigned long long>(result.value),
                                 static_cast<unsigned long long>(crossing));
                }
            }

            std::vector<int> before = parent_position_;
            for (int i = s + 1; i < c_; ++i) {
                if (parent_position_[i] == t && in_source[order_[i]]) {
                    parent_position_[i] = s;
                }
            }

            const int parent_of_t = parent_position_[t];
            if (parent_of_t != t && in_source[order_[parent_of_t]]) {
                parent_position_[s] = parent_of_t;
                parent_position_[t] = s;
                std::swap(tree_weight_[s], tree_weight_[t]);
                tree_weight_[t] = result.value;
            }
            if (std::getenv("MINCUT_DEBUG") != nullptr) {
                std::fprintf(stderr,
                             "gh s=%d v=%d t=%d v=%d flow=%llu beforeP=%d "
                             "afterP=%d cut={",
                             s, source_vertex, t, sink_vertex,
                             static_cast<unsigned long long>(result.value),
                             before[parent_position_[s]],
                             parent_position_[s]);
                for (int i = 0; i < c_; ++i) {
                    if (in_source[order_[i]]) {
                        std::fprintf(stderr, "%d ", order_[i]);
                    }
                }
                std::fprintf(stderr, "}\n");
            }
        }
        if (std::getenv("MINCUT_DEBUG") != nullptr) {
            for (int i = 1; i < c_; ++i) {
                std::vector<std::uint8_t> side(c_, 0);
                const int child = order_[i];
                std::vector<int> stack{order_[0]};
                std::vector<std::uint8_t> seen(c_, 0);
                seen[order_[0]] = 1;
                side[order_[0]] = 1;
                std::vector<std::vector<int>> children(c_);
                for (int j = 1; j < c_; ++j) {
                    children[order_[parent_position_[j]]].push_back(order_[j]);
                }
                while (!stack.empty()) {
                    int v = stack.back();
                    stack.pop_back();
                    for (int w : children[v]) {
                        if (!seen[w]) {
                            seen[w] = 1;
                            side[w] = 1;
                            stack.push_back(w);
                        }
                    }
                }
                (void)child;
                Cap crossing = Cap(0);
                for (std::size_t e = 0; e < edge_u_.size(); ++e) {
                    if (side[edge_u_[e]] != side[edge_v_[e]]) {
                        crossing += edge_capacity_[e];
                    }
                }
                if (crossing != tree_weight_[i]) {
                    std::fprintf(stderr,
                                 "tree edge %d weight=%llu complementCut=%llu\n",
                                 i,
                                 static_cast<unsigned long long>(
                                     tree_weight_[i]),
                                 static_cast<unsigned long long>(crossing));
                }
            }
            for (int i = 0; i < c_; ++i) {
                std::fprintf(stderr, "tree i=%d v=%d ppos=%d pv=%d w=%llu\n",
                             i, order_[i], parent_position_[i],
                             order_[parent_position_[i]],
                             static_cast<unsigned long long>(tree_weight_[i]));
            }
        }
        build_lifting();
    }

    int size() const noexcept override { return c_; }

    const std::vector<int>& global_vertices() const noexcept override {
        return global_vertices_;
    }

    CutValue path_min_value(int u, int v) const override {
        const int edge = path_min_edge(u, v);
        if (edge < 0) {
            return CutValue(static_cast<std::uint64_t>(0));
        }
        return edge_value(edge);
    }

    int path_min_edge(int u, int v) const override {
        if (u == v) {
            return -1;
        }
        if (std::getenv("MINCUT_DEBUG") != nullptr) {
            std::fprintf(stderr, "query %d %d depths %d %d\n", u, v,
                         depth_[u], depth_[v]);
        }
        int a = u;
        int b = v;
        int best = -1;
        if (depth_[a] < depth_[b]) {
            std::swap(a, b);
        }
        int difference = depth_[a] - depth_[b];
        for (int k = 0; difference != 0; ++k, difference >>= 1) {
            if ((difference & 1) == 0) {
                continue;
            }
            const int candidate = best_table_[index(k, a)];
            best = better_edge(best, candidate);
            a = up_table_[index(k, a)];
        }
        if (a == b) {
            return best;
        }
        for (int k = log_ - 1; k >= 0; --k) {
            const int up_a = up_table_[index(k, a)];
            const int up_b = up_table_[index(k, b)];
            if (up_a == up_b) {
                continue;
            }
            best = better_edge(best, best_table_[index(k, a)]);
            best = better_edge(best, best_table_[index(k, b)]);
            a = up_a;
            b = up_b;
        }
        best = better_edge(best, best_table_[index(0, a)]);
        best = better_edge(best, best_table_[index(0, b)]);
        return best;
    }

    int global_min_edge() const override {
        int best = -1;
        for (int edge = 1; edge < c_; ++edge) {
            best = better_edge(best, edge);
        }
        return best;
    }

    CutValue edge_value(int edge) const override {
        if (edge <= 0 || edge >= c_) {
            throw std::out_of_range("mincut: invalid tree edge");
        }
        return make_cut_value(tree_weight_[edge]);
    }

    void collect_cut(int tree_edge,
                     int preferred_side_vertex,
                     bool orient_preferred_vertex_to_zero,
                     std::vector<std::uint8_t>& partition,
                     CutValue& value,
                     std::vector<CutEdge>& cut_edges) const override {
        if (tree_edge <= 0 || tree_edge >= c_) {
            throw std::out_of_range("mincut: invalid tree edge");
        }
        const int child = order_[tree_edge];
        const bool subtree_is_side_one = in_subtree(child, preferred_side_vertex);
        const bool invert =
            orient_preferred_vertex_to_zero && subtree_is_side_one;

        for (int v = 0; v < c_; ++v) {
            const bool in_child_side = in_subtree(child, v);
            const std::uint8_t side =
                static_cast<std::uint8_t>((in_child_side != invert) ? 1 : 0);
            partition[global_vertices_[v]] = side;
        }

        cut_edges.clear();
        if constexpr (std::is_same<Cap, u128>::value) {
            u128 total = 0;
            for (std::size_t i = 0; i < edge_u_.size(); ++i) {
                const int a = edge_u_[i];
                const int b = edge_v_[i];
                if (partition[global_vertices_[a]] ==
                    partition[global_vertices_[b]]) {
                    continue;
                }
                total += edge_capacity_[i];
                CutEdge e;
                e.u = global_vertices_[a];
                e.v = global_vertices_[b];
                e.capacity = CutValue(edge_capacity_[i]);
                cut_edges.push_back(e);
            }
            value = CutValue(total);
        } else {
            long double total = 0;
            long double compensation = 0;
            for (std::size_t i = 0; i < edge_u_.size(); ++i) {
                const int a = edge_u_[i];
                const int b = edge_v_[i];
                if (partition[global_vertices_[a]] ==
                    partition[global_vertices_[b]]) {
                    continue;
                }
                const long double term =
                    static_cast<long double>(edge_capacity_[i]);
                const long double adjusted = term - compensation;
                const long double next = total + adjusted;
                compensation = (next - total) - adjusted;
                total = next;

                CutEdge e;
                e.u = global_vertices_[a];
                e.v = global_vertices_[b];
                e.capacity = CutValue(static_cast<long double>(
                    edge_capacity_[i]));
                cut_edges.push_back(e);
            }
            value = CutValue(total);
        }
    }

private:
    int c_;
    std::vector<int> global_vertices_;
    std::vector<int> edge_u_;
    std::vector<int> edge_v_;
    std::vector<Cap> edge_capacity_;
    std::vector<std::vector<int>> local_adjacency_;

    std::vector<int> order_;
    std::vector<int> parent_position_;
    std::vector<Cap> tree_weight_;

    std::vector<int> depth_;
    std::vector<int> up_table_;
    std::vector<int> best_table_;
    std::vector<int> tin_;
    std::vector<int> tout_;
    int log_ = 1;
    int timer_ = 0;

    std::vector<int> spanning_dfs_order() const {
        std::vector<int> order;
        order.reserve(c_);
        std::vector<std::uint8_t> seen(c_, 0);
        std::vector<int> stack;
        for (int root = 0; root < c_; ++root) {
            if (seen[root]) {
                continue;
            }
            seen[root] = 1;
            stack.push_back(root);
            while (!stack.empty()) {
                const int v = stack.back();
                stack.pop_back();
                order.push_back(v);
                for (int e : local_adjacency_[v]) {
                    const int other = edge_u_[e] == v ? edge_v_[e] : edge_u_[e];
                    if (!seen[other]) {
                        seen[other] = 1;
                        stack.push_back(other);
                    }
                }
            }
        }
        return order;
    }

    int index(int k, int v) const {
        return k * c_ + v;
    }

    bool edge_less(int a, int b) const {
        return tree_weight_[a] < tree_weight_[b] ||
               (tree_weight_[a] == tree_weight_[b] && a < b);
    }

    int better_edge(int a, int b) const {
        if (a < 0) {
            return b;
        }
        if (b < 0) {
            return a;
        }
        return edge_less(a, b) ? a : b;
    }

    bool in_subtree(int root, int v) const {
        return tin_[root] <= tin_[v] && tin_[v] <= tout_[root];
    }

    CutValue make_cut_value(const Cap& value) const {
        if constexpr (std::is_same<Cap, u128>::value) {
            return CutValue(value);
        } else {
            return CutValue(static_cast<long double>(value));
        }
    }

    void build_lifting() {
        depth_.assign(c_, 0);
        if (c_ == 1) {
            log_ = 1;
            up_table_.assign(1, 0);
            best_table_.assign(1, -1);
            tin_.assign(1, 0);
            tout_.assign(1, 0);
            return;
        }

        log_ = 1;
        while ((1 << log_) <= c_) {
            ++log_;
        }
        up_table_.assign(static_cast<std::size_t>(log_) * c_, 0);
        best_table_.assign(static_cast<std::size_t>(log_) * c_, -1);
        tin_.assign(c_, 0);
        tout_.assign(c_, 0);
        timer_ = 0;
        std::vector<std::vector<std::pair<int, int>>> children(c_);
        for (int i = 1; i < c_; ++i) {
            const int v = order_[i];
            const int p = order_[parent_position_[i]];
            children[p].emplace_back(v, i);
        }
        struct Frame {
            int v;
            std::size_t next;
        };
        std::vector<Frame> stack;
        stack.push_back({order_[0], 0});
        tin_[order_[0]] = timer_++;
        depth_[order_[0]] = 0;
        up_table_[index(0, order_[0])] = order_[0];
        best_table_[index(0, order_[0])] = -1;
        while (!stack.empty()) {
            Frame& frame = stack.back();
            if (frame.next < children[frame.v].size()) {
                const int child = children[frame.v][frame.next].first;
                const int tree_edge = children[frame.v][frame.next].second;
                ++frame.next;
                depth_[child] = depth_[frame.v] + 1;
                up_table_[index(0, child)] = frame.v;
                best_table_[index(0, child)] = tree_edge;
                tin_[child] = timer_++;
                stack.push_back({child, 0});
            } else {
                tout_[frame.v] = timer_ - 1;
                stack.pop_back();
            }
        }
        for (int k = 1; k < log_; ++k) {
            for (int v = 0; v < c_; ++v) {
                const int middle = up_table_[index(k - 1, v)];
                up_table_[index(k, v)] =
                    up_table_[index(k - 1, middle)];
                best_table_[index(k, v)] =
                    better_edge(best_table_[index(k - 1, v)],
                                best_table_[index(k - 1, middle)]);
            }
        }
    }
};

}  // namespace

CutValue::CutValue(double value)
    : exact_integer_(false),
      integer_value_(0),
      approx_value_(static_cast<long double>(value)) {}

CutValue::CutValue(long double value)
    : exact_integer_(false),
      integer_value_(0),
      approx_value_(value) {}

CutValue::CutValue(std::uint64_t value)
    : exact_integer_(true),
      integer_value_(static_cast<unsigned __int128>(value)),
      approx_value_(static_cast<long double>(value)) {}

CutValue::CutValue(unsigned __int128 value)
    : exact_integer_(true),
      integer_value_(value),
      approx_value_(static_cast<long double>(value)) {}

uint64_t CutValue::checked_uint64() const {
    if (exact_integer_) {
        if (integer_value_ >
            static_cast<unsigned __int128>(
                std::numeric_limits<std::uint64_t>::max())) {
            throw std::overflow_error(
                "mincut: exact cut value does not fit in uint64_t");
        }
        return static_cast<std::uint64_t>(integer_value_);
    }
    if (!std::isfinite(approx_value_)) {
        throw std::overflow_error("mincut: non-finite cut value");
    }
    if (approx_value_ < 0 ||
        approx_value_ >
            static_cast<long double>(
                std::numeric_limits<std::uint64_t>::max())) {
        throw std::overflow_error(
            "mincut: floating cut value does not fit in uint64_t");
    }
    return static_cast<std::uint64_t>(approx_value_);
}

std::string CutValue::to_string() const {
    if (exact_integer_) {
        return u128_to_string(integer_value_);
    }
    std::ostringstream out;
    out.precision(std::numeric_limits<long double>::max_digits10);
    out << approx_value_;
    return out.str();
}

CutValue& CutValue::operator+=(const CutValue& other) {
    if (exact_integer_ && other.exact_integer_) {
        integer_value_ += other.integer_value_;
    } else {
        exact_integer_ = false;
        integer_value_ = 0;
    }
    approx_value_ += other.approx_value_;
    return *this;
}

CutValue& CutValue::operator-=(const CutValue& other) {
    if (exact_integer_ && other.exact_integer_) {
        integer_value_ -= other.integer_value_;
    } else {
        exact_integer_ = false;
        integer_value_ = 0;
    }
    approx_value_ -= other.approx_value_;
    return *this;
}

bool operator==(const CutValue& lhs, const CutValue& rhs) {
    if (lhs.exact_integer_ && rhs.exact_integer_) {
        return lhs.integer_value_ == rhs.integer_value_;
    }
    return lhs.approx_value_ == rhs.approx_value_;
}

bool operator<(const CutValue& lhs, const CutValue& rhs) {
    if (lhs.exact_integer_ && rhs.exact_integer_) {
        return lhs.integer_value_ < rhs.integer_value_;
    }
    return lhs.approx_value_ < rhs.approx_value_;
}

std::ostream& operator<<(std::ostream& os, const CutValue& value) {
    os << value.to_string();
    return os;
}

struct MinCutGraph::Impl {
    int n = 0;
    std::size_t edge_count = 0;
    bool has_floating = false;
    bool built = false;
    bool integer_mode = true;
    std::vector<EdgeRecord> records;

    int component_count = 0;
    std::vector<int> component_of;
    std::vector<int> local_of;
    std::vector<std::unique_ptr<ComponentBase>> components;

    Impl() = default;
    explicit Impl(int vertices)
        : n(vertices), component_of(vertices, -1), local_of(vertices, -1) {
        if (n < 0) {
            throw std::invalid_argument(
                "mincut: vertex count must not be negative");
        }
        records.reserve(0);
    }

    Impl(const Impl& other)
        : n(other.n),
          edge_count(other.edge_count),
          has_floating(other.has_floating),
          built(false),
          integer_mode(other.integer_mode),
          records(other.records),
          component_of(n, -1),
          local_of(n, -1) {}

    void clear_built() {
        built = false;
        component_count = 0;
        components.clear();
        component_of.assign(n, -1);
        local_of.assign(n, -1);
    }

    void add_edge(int u, int v, bool integer, uint64_t integer_value,
                  long double floating_value) {
        if (built) {
            throw std::logic_error(
                "mincut: cannot add edges after build()");
        }
        if (u < 0 || u >= n || v < 0 || v >= n) {
            throw std::out_of_range("mincut: edge endpoint out of range");
        }
        EdgeRecord record;
        record.u = u;
        record.v = v;
        record.integer_capacity = integer;
        record.integer_value = integer_value;
        record.floating_value = floating_value;
        records.push_back(record);
        if (!integer) {
            has_floating = true;
        }
    }

    void build() {
        if (built) {
            return;
        }
        integer_mode = !has_floating;
        components.clear();
        component_of.assign(n, -1);
        local_of.assign(n, -1);

        if (n == 0) {
            component_count = 0;
            built = true;
            return;
        }

        struct MergedEdge {
            int u;
            int v;
            u128 integer_capacity;
            long double floating_capacity;
        };
        std::vector<MergedEdge> merged;
        merged.reserve(records.size());

        if (integer_mode) {
            std::vector<std::pair<std::uint64_t, std::size_t>> keyed;
            keyed.reserve(records.size());
            for (std::size_t i = 0; i < records.size(); ++i) {
                const EdgeRecord& r = records[i];
                if (r.u == r.v || r.integer_value == 0) {
                    continue;
                }
                const int lo = std::min(r.u, r.v);
                const int hi = std::max(r.u, r.v);
                const std::uint64_t key =
                    static_cast<std::uint64_t>(lo) * static_cast<std::uint64_t>(n) +
                    static_cast<std::uint64_t>(hi);
                keyed.emplace_back(key, i);
            }
            std::sort(keyed.begin(), keyed.end(),
                      [](const auto& a, const auto& b) {
                          if (a.first != b.first) {
                              return a.first < b.first;
                          }
                          return a.second < b.second;
                      });
            for (std::size_t i = 0; i < keyed.size();) {
                std::size_t j = i;
                u128 total = 0;
                const EdgeRecord& first = records[keyed[i].second];
                const int a = std::min(first.u, first.v);
                const int b = std::max(first.u, first.v);
                while (j < keyed.size() &&
                       keyed[j].first == keyed[i].first) {
                    total += static_cast<u128>(
                        records[keyed[j].second].integer_value);
                    ++j;
                }
                merged.push_back({a, b, total, 0});
                i = j;
            }
        } else {
            std::vector<std::pair<std::uint64_t, std::size_t>> keyed;
            keyed.reserve(records.size());
            for (std::size_t i = 0; i < records.size(); ++i) {
                const EdgeRecord& r = records[i];
                const long double weight =
                    r.integer_capacity
                        ? static_cast<long double>(r.integer_value)
                        : r.floating_value;
                if (r.u == r.v || weight == 0.0L) {
                    continue;
                }
                const int lo = std::min(r.u, r.v);
                const int hi = std::max(r.u, r.v);
                const std::uint64_t key =
                    static_cast<std::uint64_t>(lo) * static_cast<std::uint64_t>(n) +
                    static_cast<std::uint64_t>(hi);
                keyed.emplace_back(key, i);
            }
            std::sort(keyed.begin(), keyed.end(),
                      [](const auto& a, const auto& b) {
                          if (a.first != b.first) {
                              return a.first < b.first;
                          }
                          return a.second < b.second;
                      });
            for (std::size_t i = 0; i < keyed.size();) {
                std::size_t j = i;
                long double total = 0;
                const EdgeRecord& first = records[keyed[i].second];
                const int a = std::min(first.u, first.v);
                const int b = std::max(first.u, first.v);
                while (j < keyed.size() &&
                       keyed[j].first == keyed[i].first) {
                    const EdgeRecord& r = records[keyed[j].second];
                    total += r.integer_capacity
                                 ? static_cast<long double>(r.integer_value)
                                 : r.floating_value;
                    ++j;
                }
                merged.push_back({a, b, 0, total});
                i = j;
            }
        }

        edge_count = merged.size();

        DisjointSet dsu(n);
        for (const MergedEdge& e : merged) {
            dsu.unite(e.u, e.v);
        }
        std::vector<int> root_to_component(n, -1);
        std::vector<std::vector<int>> component_vertices;
        for (int v = 0; v < n; ++v) {
            const int root = dsu.find(v);
            int& index = root_to_component[root];
            if (index < 0) {
                index = static_cast<int>(component_vertices.size());
                component_vertices.emplace_back();
            }
            component_of[v] = index;
            local_of[v] = static_cast<int>(component_vertices[index].size());
            component_vertices[index].push_back(v);
        }
        component_count = static_cast<int>(component_vertices.size());

        std::vector<std::vector<int>> component_edge_indices(component_count);
        for (std::size_t i = 0; i < merged.size(); ++i) {
            const int comp = component_of[merged[i].u];
            component_edge_indices[comp].push_back(static_cast<int>(i));
        }

        components.reserve(component_count);
        for (int comp = 0; comp < component_count; ++comp) {
            const std::vector<int>& vertices = component_vertices[comp];
            const int c = static_cast<int>(vertices.size());
            std::vector<int> eu;
            std::vector<int> ev;
            eu.reserve(component_edge_indices[comp].size());
            ev.reserve(component_edge_indices[comp].size());
            for (int edge_index : component_edge_indices[comp]) {
                eu.push_back(local_of[merged[edge_index].u]);
                ev.push_back(local_of[merged[edge_index].v]);
            }
            if (integer_mode) {
                std::vector<u128> capacity;
                capacity.reserve(component_edge_indices[comp].size());
                for (int edge_index : component_edge_indices[comp]) {
                    capacity.push_back(merged[edge_index].integer_capacity);
                }
                auto component = std::make_unique<Component<u128>>(
                    c, vertices, std::move(eu), std::move(ev),
                    std::move(capacity));
                component->build_tree();
                components.push_back(std::move(component));
            } else {
                std::vector<long double> capacity;
                capacity.reserve(component_edge_indices[comp].size());
                for (int edge_index : component_edge_indices[comp]) {
                    capacity.push_back(merged[edge_index].floating_capacity);
                }
                auto component = std::make_unique<Component<long double>>(
                    c, vertices, std::move(eu), std::move(ev),
                    std::move(capacity));
                component->build_tree();
                components.push_back(std::move(component));
            }
        }
        built = true;
    }

    void check_vertex(int v) const {
        if (v < 0 || v >= n) {
            throw std::out_of_range("mincut: vertex id out of range");
        }
    }

    GlobalMinCut global_cut() {
        build();
        GlobalMinCut result;
        result.partition.assign(n, 0);

        if (n == 0) {
            result.value = CutValue(static_cast<std::uint64_t>(0));
            result.min_cut_value = result.value;
            return result;
        }

        if (component_count > 1) {
            const int first_component = component_of[0];
            for (int v = 0; v < n; ++v) {
                result.partition[v] =
                    component_of[v] == first_component ? 0 : 1;
            }
            result.side = result.partition;
            result.value = CutValue(static_cast<std::uint64_t>(0));
            result.min_cut_value = result.value;
            return result;
        }

        const ComponentBase& component = *components[0];
        const int tree_edge = component.global_min_edge();
        if (tree_edge < 0) {
            result.value = CutValue(static_cast<std::uint64_t>(0));
            result.min_cut_value = result.value;
            result.side = result.partition;
            return result;
        }
        component.collect_cut(tree_edge, 0, false, result.partition,
                              result.value, result.cut_edges);
        result.min_cut_value = result.value;
        result.side = result.partition;
        result.edges = result.cut_edges;
        return result;
    }

    CutValue pair_value(int s, int t) {
        build();
        check_vertex(s);
        check_vertex(t);
        if (s == t || component_of[s] != component_of[t]) {
            return CutValue(static_cast<std::uint64_t>(0));
        }
        const ComponentBase& component = *components[component_of[s]];
        return component.path_min_value(local_of[s], local_of[t]);
    }

    PairMinCut pair_cut(int s, int t) {
        build();
        check_vertex(s);
        check_vertex(t);
        PairMinCut result;
        result.partition.assign(n, 0);
        if (s == t) {
            result.value = CutValue(static_cast<std::uint64_t>(0));
            result.min_cut_value = result.value;
            return result;
        }
        if (component_of[s] != component_of[t]) {
            result.value = CutValue(static_cast<std::uint64_t>(0));
            result.min_cut_value = result.value;
            return result;
        }
        const ComponentBase& component = *components[component_of[s]];
        const int tree_edge =
            component.path_min_edge(local_of[s], local_of[t]);
        if (tree_edge < 0) {
            result.value = CutValue(static_cast<std::uint64_t>(0));
            result.min_cut_value = result.value;
            return result;
        }
        component.collect_cut(tree_edge, local_of[s], true, result.partition,
                              result.value, result.cut_edges);
        result.min_cut_value = result.value;
        result.edges = result.cut_edges;
        return result;
    }
};

MinCutGraph::MinCutGraph(int vertex_count)
    : impl_(std::make_unique<Impl>(vertex_count)) {}

MinCutGraph::~MinCutGraph() = default;

MinCutGraph::MinCutGraph(MinCutGraph&&) noexcept = default;
MinCutGraph& MinCutGraph::operator=(MinCutGraph&&) noexcept = default;

MinCutGraph::MinCutGraph(const MinCutGraph& other)
    : impl_(std::make_unique<Impl>(*other.impl_)) {}

MinCutGraph& MinCutGraph::operator=(const MinCutGraph& other) {
    if (this != &other) {
        impl_ = std::make_unique<Impl>(*other.impl_);
    }
    return *this;
}

int MinCutGraph::vertex_count() const noexcept {
    return impl_ ? impl_->n : 0;
}

std::size_t MinCutGraph::edge_count() const {
    return impl_ ? impl_->edge_count : 0;
}

void MinCutGraph::reserve_edges(std::size_t count) {
    impl_->records.reserve(count);
}

void MinCutGraph::add_edge(vertex_id u, vertex_id v, double capacity) {
    if (!std::isfinite(capacity)) {
        throw std::invalid_argument(
            "mincut: edge capacity must be finite");
    }
    if (capacity < 0) {
        throw std::invalid_argument(
            "mincut: edge capacity must not be negative");
    }
    impl_->add_edge(u, v, false, 0, static_cast<long double>(capacity));
}

void MinCutGraph::add_edge(vertex_id u, vertex_id v, long double capacity) {
    if (!std::isfinite(capacity)) {
        throw std::invalid_argument(
            "mincut: edge capacity must be finite");
    }
    if (capacity < 0) {
        throw std::invalid_argument(
            "mincut: edge capacity must not be negative");
    }
    impl_->add_edge(u, v, false, 0, capacity);
}

void MinCutGraph::add_edge(vertex_id u, vertex_id v,
                           std::uint64_t capacity) {
    impl_->add_edge(u, v, true, capacity, 0);
}

void MinCutGraph::add_edge_integer(vertex_id u, vertex_id v,
                                   std::uint64_t capacity) {
    impl_->add_edge(u, v, true, capacity, 0);
}

void MinCutGraph::build() {
    impl_->build();
}

void MinCutGraph::ensure_built() const {
    if (!impl_->built) {
        impl_->build();
    }
}

GlobalMinCut MinCutGraph::global_min_cut() {
    return impl_->global_cut();
}

CutValue MinCutGraph::min_cut(vertex_id s, vertex_id t) {
    return impl_->pair_value(s, t);
}

PairMinCut MinCutGraph::min_cut_edges(vertex_id s, vertex_id t) {
    return impl_->pair_cut(s, t);
}

std::vector<CutValue> MinCutGraph::min_cut_values(
    const std::vector<std::pair<vertex_id, vertex_id>>& pairs) {
    impl_->build();
    std::vector<CutValue> values;
    values.reserve(pairs.size());
    for (const auto& pair : pairs) {
        values.push_back(impl_->pair_value(pair.first, pair.second));
    }
    return values;
}

std::vector<PairMinCut> MinCutGraph::min_cut_edges(
    const std::vector<std::pair<vertex_id, vertex_id>>& pairs) {
    impl_->build();
    std::vector<PairMinCut> values;
    values.reserve(pairs.size());
    for (const auto& pair : pairs) {
        values.push_back(impl_->pair_cut(pair.first, pair.second));
    }
    return values;
}

}  // namespace mincut
