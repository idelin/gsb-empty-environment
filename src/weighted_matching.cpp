#include "weighted_matching.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

namespace wgm {

namespace {

constexpr std::uint32_t kNone = 0xFFFFFFFFu;
constexpr std::int8_t kUnlabeled = -1;
constexpr std::int8_t kOuter = 0;
constexpr std::int8_t kInner = 1;

struct Adj {
    std::uint32_t to = kNone;
    std::uint32_t edge = 0;  // oriented edge id (2*i or 2*i+1)
    std::uint32_t child = kNone;
};

inline bool is_blossom_id(std::uint32_t x, std::uint32_t n) noexcept {
    return x >= n;
}

inline std::uint32_t reverse_dir(std::uint32_t dir) noexcept {
    return dir ^ 1u;
}

}  // namespace

const char* status_name(Status status) noexcept {
    switch (status) {
        case Status::Ok: return "ok";
        case Status::InvalidArgument: return "invalid_argument";
        case Status::InvalidVertex: return "invalid_vertex";
        case Status::OutOfMemory: return "out_of_memory";
        case Status::InternalError: return "internal_error";
    }
    return "unknown";
}

const char* mode_name(Mode mode) noexcept {
    switch (mode) {
        case Mode::MaximumWeight: return "maximum_weight";
        case Mode::MaximumCardinalityThenWeight:
            return "maximum_cardinality_then_weight";
    }
    return "unknown";
}

std::string format_i128(i128 value) {
    if (value == 0) {
        return "0";
    }
    bool negative = value < 0;
    u128 mag = negative
        ? static_cast<u128>(-(value + 1)) + 1u
        : static_cast<u128>(value);

    char buffer[64];
    char* end = buffer + sizeof(buffer);
    char* p = end;
    while (mag != 0) {
        *--p = static_cast<char>('0' + static_cast<int>(mag % 10u));
        mag /= 10u;
    }
    if (negative) {
        *--p = '-';
    }
    return std::string(p, end);
}

std::ostream& operator<<(std::ostream& os, i128 value) {
    return os << format_i128(value);
}

struct MatchingSolver::Impl {
    static constexpr std::uint32_t kInitialVertices = 1024;
    static constexpr std::uint32_t kInitialEdges = 4096;

    struct StoredEdge {
        std::uint32_t u = 0;
        std::uint32_t v = 0;
        std::int64_t w = 0;
    };

    std::uint32_t capacity_vertices = 0;
    std::uint32_t capacity_edges = 0;
    std::uint32_t n = 0;
    std::uint32_t nx = 0;

    std::vector<StoredEdge> edges;
    std::vector<std::uint32_t> incident;  // per vertex input edge indices, flat
    std::vector<std::uint32_t> incident_begin;

    // Top-level contraction graph.  Entry i in adj[x] means the best edge
    // from the subtree of x to subtree `to`; `edge` is oriented x -> to and
    // `child` is the immediate child of x containing the tail endpoint.
    std::vector<std::vector<Adj>> adj;
    std::vector<std::vector<Adj>> view;

    // Laminar blossom representation.  Node ids < n are original vertices;
    // ids >= n are nontrivial blossoms.
    std::vector<std::uint32_t> child_begin;
    std::vector<std::uint32_t> child_end;
    std::vector<std::vector<std::uint32_t>> children;
    std::vector<std::vector<std::uint32_t>> conn;  // oriented i -> i+1
    std::vector<std::uint32_t> parent_node;
    std::vector<std::uint32_t> top_node;
    std::vector<std::uint32_t> base_vertex;
    std::vector<std::uint32_t> mate;
    std::vector<std::uint32_t> mate_edge;  // oriented vertex -> mate
    std::vector<std::uint32_t> parent_top;
    std::vector<std::uint32_t> parent_edge;
    std::vector<i128> lab;
    std::vector<std::int8_t> label;
    std::vector<std::uint32_t> slack_edge;
    std::vector<std::uint32_t> queue;
    std::vector<std::uint32_t> visit_stamp;
    std::uint32_t stamp = 0;
    std::uint32_t set_match_depth = 0;

    // Work arrays for merging contraction adjacency.
    std::vector<std::uint32_t> mark;
    std::vector<std::uint32_t> mark_stamp;
    std::vector<Adj> merged;

    // Output storage.
    std::vector<MatchedEdge> out_matching;
    std::vector<i128> out_vertex_dual2;
    std::vector<BlossomNode> out_blossoms;
    std::vector<std::uint32_t> out_children;
    std::vector<std::uint32_t> export_ids;  // internal id -> export index+1
    std::vector<std::uint32_t> export_stack;

    i128 bonus = 0;
    bool max_cardinality = false;

    explicit Impl(std::uint32_t vcap, std::uint32_t ecap)
        : capacity_vertices(vcap), capacity_edges(ecap) {
        allocate();
    }

    void allocate() {
        std::uint32_t node_cap = capacity_vertices ? 2u * capacity_vertices + 2u : 2u;
        std::uint32_t edge_cap = capacity_edges ? 2u * capacity_edges : 2u;

        edges.resize(capacity_edges);
        incident_begin.resize(capacity_vertices + 1u);
        incident.resize(edge_cap);
        adj.resize(node_cap);
        view.resize(node_cap);
        child_begin.resize(node_cap);
        child_end.resize(node_cap);
        children.resize(node_cap);
        conn.resize(node_cap);
        parent_node.resize(node_cap);
        top_node.resize(node_cap);
        base_vertex.resize(node_cap);
        mate.resize(capacity_vertices);
        mate_edge.resize(capacity_vertices);
        parent_top.resize(node_cap);
        parent_edge.resize(node_cap);
        lab.resize(node_cap);
        label.resize(node_cap);
        slack_edge.resize(node_cap);
        queue.reserve(node_cap);
        visit_stamp.resize(node_cap);
        mark.resize(node_cap);
        mark_stamp.resize(node_cap);
        merged.reserve(node_cap);
        out_matching.reserve(capacity_vertices / 2u + 1u);
        out_vertex_dual2.resize(capacity_vertices);
        out_blossoms.reserve(capacity_vertices);
        out_children.reserve(2u * capacity_vertices + 2u);
        export_ids.resize(node_cap);
        export_stack.reserve(node_cap);
    }

    inline std::uint32_t edge_u(std::uint32_t dir) const noexcept {
        const StoredEdge& e = edges[dir >> 1u];
        return (dir & 1u) ? e.v : e.u;
    }

    inline std::uint32_t edge_v(std::uint32_t dir) const noexcept {
        const StoredEdge& e = edges[dir >> 1u];
        return (dir & 1u) ? e.u : e.v;
    }

    inline i128 edge_weight(std::uint32_t dir) const noexcept {
        i128 w = static_cast<i128>(edges[dir >> 1u].w);
        return w + bonus;
    }

    inline i128 slack_of(std::uint32_t dir) const noexcept {
        if (dir == kNone) {
            return std::numeric_limits<i128>::max();
        }
        return lab[edge_u(dir)] + lab[edge_v(dir)] - 2 * edge_weight(dir);
    }

    inline std::uint32_t top_of(std::uint32_t x) const noexcept {
        return top_node[x];
    }

    inline std::uint32_t mate_top(std::uint32_t x) const noexcept {
        std::uint32_t bv = base_vertex[x];
        std::uint32_t m = mate[bv];
        if (m == kNone) {
            return kNone;
        }
        return top_node[m];
    }

    inline std::uint32_t mate_dir_top(std::uint32_t x) const noexcept {
        return mate_edge[base_vertex[x]];
    }

    void clear_node(std::uint32_t x) {
        adj[x].clear();
        view[x].clear();
        children[x].clear();
        conn[x].clear();
        parent_node[x] = kNone;
        top_node[x] = x;
        base_vertex[x] = x;
        parent_top[x] = kNone;
        parent_edge[x] = kNone;
        lab[x] = 0;
        label[x] = kUnlabeled;
        slack_edge[x] = kNone;
    }

    std::uint32_t find_child(std::uint32_t b, std::uint32_t vertex) const {
        std::uint32_t cur = vertex;
        while (cur != kNone && parent_node[cur] != b) {
            cur = parent_node[cur];
        }
        return cur;
    }

    std::uint32_t subtree_depth = 0;

    void set_top_subtree(std::uint32_t x, std::uint32_t new_top) {
        ++subtree_depth;
        if (subtree_depth > 10000) {
            std::fprintf(stderr, "set_top_subtree explosion x=%u top=%u\n", x, new_top);
            std::abort();
        }
        top_node[x] = new_top;
        if (is_blossom_id(x, n)) {
            for (std::uint32_t c : children[x]) {
                set_top_subtree(c, new_top);
            }
        }
        --subtree_depth;
    }

    void set_slack_from(std::uint32_t x, const Adj& a) {
        std::uint32_t y = a.to;
        if (y == kNone || top_node[y] != y) {
            return;
        }
        std::int8_t ly = label[y];
        if (ly != kUnlabeled && ly != kOuter) {
            return;
        }
        if (slack_edge[y] == kNone || slack_of(a.edge) < slack_of(slack_edge[y])) {
            slack_edge[y] = a.edge;
        }
    }

    void recompute_slack() {
        for (std::uint32_t x = 0; x < nx; ++x) {
            if (top_node[x] == x) {
                slack_edge[x] = kNone;
            }
        }
        for (std::uint32_t a = 0; a < nx; ++a) {
            if (top_node[a] != a || label[a] != kOuter) {
                continue;
            }
            for (const Adj& e : view[a]) {
                std::uint32_t y = e.to;
                if (y == kNone || top_node[y] != y) {
                    continue;
                }
                if (label[y] == kOuter || label[y] == kUnlabeled) {
                    if (slack_edge[y] == kNone ||
                        slack_of(e.edge) < slack_of(slack_edge[y])) {
                        slack_edge[y] = e.edge;
                    }
                }
            }
        }
    }

    // Reverses the sub-list [1, size) and repairs the cyclic connection array.
    std::uint32_t get_pr(std::uint32_t b, std::uint32_t child_id) {
        auto& ch = children[b];
        std::uint32_t m = static_cast<std::uint32_t>(ch.size());
        std::uint32_t pos = 0;
        while (pos < m && ch[pos] != child_id) {
            ++pos;
        }
        if (pos == m) {
            return kNone;
        }
        if ((pos & 1u) == 0u) {
            return pos;
        }

        auto& ce = conn[b];
        std::reverse(ch.begin() + 1, ch.end());
        std::vector<std::uint32_t> old = ce;
        ce.resize(m);
        ce[0] = reverse_dir(old[m - 1u]);
        for (std::uint32_t i = 1; i < m; ++i) {
            ce[i] = reverse_dir(old[m - i - 1u]);
        }
        return m - pos;
    }

    void rotate_blossom(std::uint32_t b, std::uint32_t pos) {
        auto& ch = children[b];
        auto& ce = conn[b];
        std::uint32_t m = static_cast<std::uint32_t>(ch.size());
        if (m == 0 || pos == 0) {
            return;
        }
        std::vector<std::uint32_t> old_ch = ch;
        std::vector<std::uint32_t> old_ce = ce;
        for (std::uint32_t i = 0; i < m; ++i) {
            ch[i] = old_ch[(pos + i) % m];
            ce[i] = old_ce[(pos + i) % m];
        }
    }

    std::uint32_t connection_edge(std::uint32_t a, std::uint32_t b) const {
        if (mate_top(a) == b) {
            return mate_dir_top(a);
        }
        if (mate_top(b) == a) {
            return reverse_dir(mate_dir_top(b));
        }
        if (parent_top[b] == a) {
            return parent_edge[b];
        }
        if (parent_top[a] == b) {
            return reverse_dir(parent_edge[a]);
        }
        return kNone;
    }

    void rebuild_adjacency(std::uint32_t b) {
        auto& out = adj[b];
        out.clear();
        ++stamp;
        for (std::uint32_t c : children[b]) {
            for (const Adj& a : adj[c]) {
                std::uint32_t y = a.to;
                if (y == kNone) {
                    continue;
                }
                if (top_node[y] == b) {
                    continue;
                }
                if (mark_stamp[y] != stamp) {
                    mark_stamp[y] = stamp;
                    mark[y] = static_cast<std::uint32_t>(out.size());
                    out.push_back(Adj{y, a.edge, c});
                } else {
                    Adj& cur = out[mark[y]];
                    if (cur.edge == kNone || slack_of(a.edge) < slack_of(cur.edge)) {
                        cur = Adj{y, a.edge, c};
                    }
                }
            }
        }
    }

    void refresh_views() {
        for (std::uint32_t a = 0; a < nx; ++a) {
            if (top_node[a] != a) {
                continue;
            }
            auto& out = view[a];
            out.clear();
            ++stamp;
            for (const Adj& e : adj[a]) {
                std::uint32_t y = top_node[e.to];
                if (y == kNone || y == a) {
                    continue;
                }
                if (mark_stamp[y] != stamp) {
                    mark_stamp[y] = stamp;
                    mark[y] = static_cast<std::uint32_t>(out.size());
                    out.push_back(Adj{y, e.edge, e.child});
                } else {
                    Adj& cur = out[mark[y]];
                    if (cur.edge == kNone || slack_of(e.edge) < slack_of(cur.edge)) {
                        cur = Adj{y, e.edge, e.child};
                    }
                }
            }
        }
    }

    void set_match(std::uint32_t u, std::uint32_t v, std::uint32_t dir) {
        ++set_match_depth;
        if (set_match_depth > 1000) {
            std::fprintf(stderr,
                         "set_match depth explosion u=%u v=%u dir=%u\n",
                         u, v, dir);
            std::abort();
        }
        if (u < n) {
            std::uint32_t ta = edge_u(dir);
            std::uint32_t hb = edge_v(dir);
            mate[ta] = hb;
            mate[hb] = ta;
            mate_edge[ta] = dir;
            mate_edge[hb] = reverse_dir(dir);
            --set_match_depth;
            return;
        }

        std::uint32_t tail = edge_u(dir);
        std::uint32_t c = find_child(u, tail);
        std::uint32_t pr = get_pr(u, c);

        for (std::uint32_t i = 0; i < pr; i += 2u) {
            std::uint32_t a = children[u][i];
            std::uint32_t b = children[u][i + 1u];
            std::uint32_t ed = conn[u][i];
            set_match(a, b, ed);
        }

        set_match(c, v, dir);

        if (pr != 0) {
            rotate_blossom(u, pr);
        }
        base_vertex[u] = base_vertex[children[u][0]];
        --set_match_depth;
    }

    std::uint32_t augment_depth = 0;

    void augment_side(std::uint32_t u,
                      std::uint32_t old_mate,
                      std::uint32_t v,
                      std::uint32_t dir) {
        ++augment_depth;
        if (augment_depth > 10000) {
            std::fprintf(stderr, "augment explosion u=%u v=%u dir=%u\n", u, v, dir);
            std::abort();
        }
        while (true) {
            set_match(u, v, dir);
            if (old_mate == kNone) {
                break;
            }
            std::uint32_t parent = parent_top[old_mate];
            if (parent == kNone) {
                break;
            }
            std::uint32_t parent_old_mate = mate_top(parent);
            set_match(old_mate, parent, reverse_dir(parent_edge[old_mate]));
            u = parent;
            v = old_mate;
            dir = parent_edge[old_mate];
            old_mate = parent_old_mate;
        }
        --augment_depth;
    }

    std::uint32_t lca(std::uint32_t u, std::uint32_t v) {
        ++stamp;
        std::uint32_t guard = 0;
        while (u != kNone || v != kNone) {
            if (++guard > 10000) {
                std::fprintf(stderr, "lca explosion u=%u v=%u\n", u, v);
                std::abort();
            }
            if (u != kNone) {
                if (visit_stamp[u] == stamp) {
                    return u;
                }
                visit_stamp[u] = stamp;
                std::uint32_t mt = mate_top(u);
                u = (mt == kNone) ? kNone : parent_top[mt];
            }
            std::swap(u, v);
        }
        return kNone;
    }

    void add_blossom(std::uint32_t u, std::uint32_t anc, std::uint32_t v) {
        std::uint32_t b = n;
        while (b < nx && top_node[b] != 0) {
            ++b;
        }
        if (b == nx) {
            nx = b + 1u;
        }
        children[b].clear();
        conn[b].clear();

        std::vector<std::uint32_t> left;
        std::uint32_t cur = u;
        std::uint32_t path_guard = 0;
        while (cur != anc) {
            if (++path_guard > 10000) {
                std::fprintf(stderr, "add_blossom left explosion\n");
                std::abort();
            }
            left.push_back(cur);
            std::uint32_t mt = mate_top(cur);
            if (mt == kNone) break;
            left.push_back(mt);
            cur = parent_top[mt];
        }

        std::vector<std::uint32_t> right;
        cur = v;
        path_guard = 0;
        while (cur != anc) {
            if (++path_guard > 10000) {
                std::fprintf(stderr, "add_blossom right explosion\n");
                std::abort();
            }
            right.push_back(cur);
            std::uint32_t mt = mate_top(cur);
            if (mt == kNone) break;
            right.push_back(mt);
            cur = parent_top[mt];
        }

        children[b].push_back(anc);
        for (auto it = left.rbegin(); it != left.rend(); ++it) {
            children[b].push_back(*it);
        }
        for (std::uint32_t x : right) {
            children[b].push_back(x);
        }

        std::uint32_t m = static_cast<std::uint32_t>(children[b].size());
        conn[b].resize(m, kNone);
        for (std::uint32_t i = 0; i < m; ++i) {
            std::uint32_t a = children[b][i];
            std::uint32_t c = children[b][(i + 1u) % m];
            conn[b][i] = connection_edge(a, c);
        }

        for (std::uint32_t c : children[b]) {
            parent_node[c] = b;
            set_top_subtree(c, b);
        }
        top_node[b] = b;
        parent_node[b] = kNone;
        base_vertex[b] = base_vertex[anc];
        parent_top[b] = kNone;
        parent_edge[b] = kNone;
        lab[b] = 0;
        label[b] = kOuter;
        slack_edge[b] = kNone;

        rebuild_adjacency(b);
        refresh_views();

        queue.push_back(b);
        for (const Adj& a : view[b]) {
            set_slack_from(b, a);
        }
    }

    void expand_blossom(std::uint32_t b) {
        if (n == 5 && max_cardinality && nx >= 6) {
            std::fprintf(stderr, "expand begin b=%u\n", b);
        }
        std::uint32_t parent = parent_top[b];
        std::uint32_t up_edge = parent_edge[b];
        std::uint32_t inside = edge_v(up_edge);
        std::uint32_t xr = find_child(b, inside);
        if (xr == kNone) {
            std::fprintf(stderr, "expand: endpoint %u not in blossom %u\n",
                         inside, b);
            std::abort();
        }
        std::uint32_t pr = get_pr(b, xr);
        std::uint32_t m = static_cast<std::uint32_t>(children[b].size());

        std::vector<std::uint32_t> ch = children[b];
        for (std::uint32_t c : ch) {
            parent_node[c] = kNone;
            set_top_subtree(c, c);
            label[c] = kUnlabeled;
            parent_top[c] = kNone;
            parent_edge[c] = kNone;
            slack_edge[c] = kNone;
        }

        for (std::uint32_t i = 0; i < pr; i += 2u) {
            std::uint32_t xs = ch[i];
            std::uint32_t xns = ch[i + 1u];
            label[xs] = kInner;
            parent_top[xs] = xns;
            parent_edge[xs] = reverse_dir(conn[b][i]);
            label[xns] = kOuter;
            slack_edge[xs] = kNone;
            slack_edge[xns] = kNone;
            queue.push_back(xns);
        }

        label[xr] = kInner;
        parent_top[xr] = parent;
        parent_edge[xr] = up_edge;
        slack_edge[xr] = kNone;

        for (std::uint32_t i = pr + 1u; i < m; ++i) {
            std::uint32_t x = ch[i];
            label[x] = kUnlabeled;
            slack_edge[x] = kNone;
            for (const Adj& a : view[x]) {
                set_slack_from(x, a);
            }
        }

        top_node[b] = 0;
        parent_node[b] = kNone;
        label[b] = kUnlabeled;
        lab[b] = 0;
        slack_edge[b] = kNone;
        refresh_views();
        if (n == 5 && max_cardinality && nx >= 6) {
            std::fprintf(stderr, "expand end b=%u\n", b);
        }
    }

    bool on_found_edge(const Adj& a) {
        std::uint32_t u = top_node[edge_u(a.edge)];
        std::uint32_t v = a.to;
        if (label[v] == kUnlabeled) {
            label[v] = kInner;
            parent_top[v] = u;
            parent_edge[v] = a.edge;
            std::uint32_t mt = mate_top(v);
            if (mt == kNone) {
                return false;
            }
            label[mt] = kOuter;
            slack_edge[v] = kNone;
            slack_edge[mt] = kNone;
            queue.push_back(mt);
            return false;
        }
        if (label[v] == kOuter) {
            std::uint32_t anc = lca(u, v);
            if (anc == kNone) {
                std::uint32_t old_u = mate_top(u);
                std::uint32_t old_v = mate_top(v);
                augment_side(u, old_u, v, a.edge);
                augment_side(v, old_v, u, reverse_dir(a.edge));
                return true;
            }
            add_blossom(u, anc, v);
            return false;
        }
        return false;
    }

    bool matching_stage() {
        std::fill(label.begin(), label.begin() + nx, kUnlabeled);
        std::fill(slack_edge.begin(), slack_edge.begin() + nx, kNone);
        queue.clear();

        for (std::uint32_t x = 0; x < nx; ++x) {
            if (top_node[x] == x && mate_top(x) == kNone) {
                parent_top[x] = kNone;
                parent_edge[x] = kNone;
                label[x] = kOuter;
                queue.push_back(x);
            }
        }
        if (queue.empty()) {
            return false;
        }

        std::size_t qhead = 0;
        std::uint32_t iteration = 0;
        for (;;) {
            ++iteration;
            if (iteration > 100000u) {
                std::fprintf(stderr, "matching_stage explosion labels [ ");
                for (std::uint32_t z = 0; z < nx; ++z) {
                    std::fprintf(stderr, "%d ", (int)label[z]);
                }
                std::fprintf(stderr, "]\n");
                return false;
            }
            if (n == 5 && max_cardinality && nx >= 6 && iteration > 1 && iteration < 20) {
                std::fprintf(stderr, "iter %u qhead=%zu qsize=%zu\n",
                             iteration, qhead, queue.size());
            }
            while (qhead < queue.size()) {
                if (qhead > 100000u) {
                    std::fprintf(stderr, "bfs queue explosion size=%zu\n",
                                 queue.size());
                    std::abort();
                }
                std::uint32_t x = queue[qhead++];
                if (top_node[x] != x || label[x] != kOuter) {
                    continue;
                }
                for (const Adj& a : view[x]) {
                    std::uint32_t y = a.to;
                    if (y == kNone || top_node[y] != y) {
                        continue;
                    }
                    if (label[y] == kInner) {
                        continue;
                    }
                    i128 sl = slack_of(a.edge);
                    if (sl == 0) {
                        if (on_found_edge(a)) {
                            return true;
                        }
                    } else if (sl > 0 && (label[y] == kOuter || label[y] == kUnlabeled)) {
                        set_slack_from(x, a);
                    }
                }
            }

            recompute_slack();
            if (n == 5 && max_cardinality && nx >= 6) {
                std::fprintf(stderr, "PRE:");
                for (std::uint32_t z = 0; z < nx; ++z) {
                    if (top_node[z] == z) {
                        std::fprintf(stderr, " %u[%d,lab=%s,sl=%u]",
                                     z, (int)label[z],
                                     format_i128(lab[z]).c_str(),
                                     slack_edge[z]);
                    }
                }
                std::fprintf(stderr, "\n");
            }
            for (std::uint32_t aa = 0; aa < nx; ++aa) {
                if (top_node[aa] != aa) continue;
                for (const Adj& ee : view[aa]) {
                    if (ee.to == kNone || top_node[ee.to] != ee.to) continue;
                    if (aa == ee.to) continue;
                    i128 sl = slack_of(ee.edge);
                    if (sl < 0) {
                        std::fprintf(stderr,
                                     "negative slack aa=%u to=%u edge=%u sl=%s\n",
                                     aa, ee.to, ee.edge,
                                     format_i128(sl).c_str());
                    }
                }
            }
            i128 delta = std::numeric_limits<i128>::max();
            int delta_type = -1;  // 1 dual bound, 2 grow, 3 S-S, 4 expand
            std::uint32_t delta_node = kNone;

            for (std::uint32_t u = 0; u < n; ++u) {
                if (label[top_node[u]] == kOuter) {
                    if (lab[u] < delta) {
                        delta = lab[u];
                        delta_type = 1;
                        delta_node = u;
                    }
                }
            }

            for (std::uint32_t x = 0; x < nx; ++x) {
                if (top_node[x] != x || slack_edge[x] == kNone) {
                    continue;
                }
                if (label[x] == kUnlabeled) {
                    i128 sl = slack_of(slack_edge[x]);
                    if (sl < delta) {
                        delta = sl;
                        delta_type = 2;
                        delta_node = x;
                    }
                } else if (label[x] == kOuter) {
                    i128 sl = slack_of(slack_edge[x]);
                    if (sl >= 0 && sl / 2 < delta) {
                        delta = sl / 2;
                        delta_type = 3;
                        delta_node = x;
                    }
                }
            }

            for (std::uint32_t b = n; b < nx; ++b) {
                if (top_node[b] == b && label[b] == kInner && lab[b] > 0) {
                    i128 d = lab[b] / 2;
                    if (d < delta) {
                        delta = d;
                        delta_type = 4;
                        delta_node = b;
                    }
                }
            }

            if (delta == std::numeric_limits<i128>::max()) {
                return false;
            }

            for (std::uint32_t u = 0; u < n; ++u) {
                std::uint32_t t = top_node[u];
                if (label[t] == kOuter) {
                    lab[u] -= delta;
                } else if (label[t] == kInner) {
                    lab[u] += delta;
                }
            }
            for (std::uint32_t b = n; b < nx; ++b) {
                if (top_node[b] != b) {
                    continue;
                }
                if (label[b] == kOuter) {
                    lab[b] += 2 * delta;
                } else if (label[b] == kInner) {
                    lab[b] -= 2 * delta;
                }
            }

            for (std::uint32_t aa = 0; aa < nx; ++aa) {
                if (top_node[aa] != aa) continue;
                for (const Adj& ee : view[aa]) {
                    if (ee.to == kNone || top_node[ee.to] != ee.to) continue;
                    i128 sl2 = slack_of(ee.edge);
                    if (sl2 < 0) {
                        std::fprintf(stderr,
                                     "POSTDELTA neg aa=%u(%d) to=%u(%d) sl=%s d=%s type=%d\n",
                                     aa, (int)label[aa], ee.to, (int)label[ee.to],
                                     format_i128(sl2).c_str(),
                                     format_i128(delta).c_str(), delta_type);
                    }
                }
            }

            bool expanded = false;
            for (std::uint32_t b = n; b < nx; ++b) {
                if (top_node[b] == b && label[b] == kInner && lab[b] == 0) {
                    expand_blossom(b);
                    expanded = true;
                }
            }

            bool grew = false;
            for (std::uint32_t x = 0; x < nx; ++x) {
                if (top_node[x] != x || slack_edge[x] == kNone) {
                    continue;
                }
                if (label[x] != kUnlabeled && label[x] != kOuter) {
                    continue;
                }
                i128 sl = slack_of(slack_edge[x]);
                if (sl == 0) {
                    Adj a;
                    std::uint32_t de = slack_edge[x];
                    a.to = x;
                    a.edge = de;
                    a.child = kNone;
                    std::uint32_t src = top_node[edge_u(de)];
                    a.child = children[src].empty() ? src : kNone;
                    if (on_found_edge(a)) {
                        return true;
                    }
                    grew = true;
                }
            }

            if (expanded || grew) {
                continue;
            }

            if (delta_type == 1 || delta == 0) {
                return false;
            }
        }
    }

    void build_endpoint_adjacency() {
        for (std::uint32_t u = 0; u < n; ++u) {
            adj[u].clear();
        }

        for (std::uint32_t u = 0; u < n; ++u) {
            ++stamp;
            std::uint32_t begin = incident_begin[u];
            std::uint32_t end = incident_begin[u + 1u];
            for (std::uint32_t k = begin; k < end; ++k) {
                std::uint32_t ei = incident[k];
                const StoredEdge& e = edges[ei];
                std::uint32_t v = (e.u == u) ? e.v : e.u;
                if (v == u) {
                    continue;
                }
                i128 w = edge_weight(2u * ei);
                if (w <= 0) {
                    continue;
                }
                std::uint32_t dir = (e.u == u) ? (2u * ei) : (2u * ei + 1u);
                if (mark_stamp[v] != stamp) {
                    mark_stamp[v] = stamp;
                    mark[v] = static_cast<std::uint32_t>(adj[u].size());
                    adj[u].push_back(Adj{v, dir, u});
                } else {
                    Adj& cur = adj[u][mark[v]];
                    if (edge_weight(cur.edge) < w) {
                        cur = Adj{v, dir, u};
                    }
                }
            }
        }
    }

    void export_certificate() {
        out_blossoms.clear();
        out_children.clear();
        std::fill(export_ids.begin(), export_ids.begin() + nx, 0);

        // Assign export indices only to blossoms still present in the final
        // laminar forest.  Expanded blossoms have top_node == 0.
        std::uint32_t count = 0;
        for (std::uint32_t b = n; b < nx; ++b) {
            if (top_node[b] != 0) {
                export_ids[b] = ++count;
            }
        }

        out_blossoms.resize(count);
        for (std::uint32_t b = n; b < nx; ++b) {
            std::uint32_t idxp = export_ids[b];
            if (idxp == 0) {
                continue;
            }
            BlossomNode& out = out_blossoms[idxp - 1u];
            std::uint32_t par = parent_node[b];
            out.parent = (par == kNone || export_ids[par] == 0)
                ? -1
                : static_cast<std::int32_t>(export_ids[par] - 1u);
            out.first_child = 0;
            out.child_count = 0;
            out.cardinality = 0;
            out.dual2 = lab[b];
        }

        // Leaves are original vertices.  A blossom child that has already
        // been exported is referenced by n + export index.
        std::uint32_t cursor = 0;
        for (std::uint32_t b = n; b < nx; ++b) {
            std::uint32_t idxp = export_ids[b];
            if (idxp == 0) {
                continue;
            }
            out_blossoms[idxp - 1u].first_child = cursor;
            std::uint32_t cnt = 0;
            std::uint32_t card = 0;
            for (std::uint32_t c : children[b]) {
                if (is_blossom_id(c, n)) {
                    std::uint32_t ci = export_ids[c];
                    if (ci == 0) {
                        continue;
                    }
                    out_children.push_back(n + (ci - 1u));
                    card += out_blossoms[ci - 1u].cardinality;
                } else {
                    out_children.push_back(c);
                    ++card;
                }
                ++cnt;
            }
            out_blossoms[idxp - 1u].child_count = cnt;
            out_blossoms[idxp - 1u].cardinality = card;
            cursor += cnt;
        }

        out_vertex_dual2.resize(n);
        for (std::uint32_t u = 0; u < n; ++u) {
            out_vertex_dual2[u] = lab[u];
        }
    }

    Result solve(const InputEdge* input_edges,
                 std::uint32_t edge_count,
                 std::uint32_t vertex_count,
                 Mode mode,
                 std::uint32_t* matched_edge_indices) {
        Result result;
        result.mode = mode;
        result.vertex_count = vertex_count;
        result.input_edge_count = edge_count;

        if (vertex_count > capacity_vertices || edge_count > capacity_edges) {
            result.status = Status::InvalidArgument;
            return result;
        }
        if (edge_count != 0 && input_edges == nullptr) {
            result.status = Status::InvalidArgument;
            return result;
        }
        for (std::uint32_t i = 0; i < edge_count; ++i) {
            if (input_edges[i].u >= vertex_count || input_edges[i].v >= vertex_count) {
                result.status = Status::InvalidVertex;
                return result;
            }
        }

        n = vertex_count;
        nx = n;
        max_cardinality = (mode == Mode::MaximumCardinalityThenWeight);

        // Select the largest absolute input magnitude for the lexicographic
        // cardinality bonus.  The bound is the worst possible one-edge
        // cardinality tradeoff: B > (n+1) * max_abs.
        std::int64_t max_abs = 0;
        if (max_cardinality) {
            for (std::uint32_t i = 0; i < edge_count; ++i) {
                std::int64_t w = input_edges[i].weight;
                std::int64_t aw = w >= 0 ? w : static_cast<std::int64_t>(-(w + 1)) + 1;
                if (aw > max_abs) max_abs = aw;
            }
            i128 span = static_cast<i128>(n + 1u) * static_cast<i128>(max_abs) + 1;
            bonus = span;
        } else {
            bonus = 0;
        }

        for (std::uint32_t i = 0; i < edge_count; ++i) {
            edges[i] = StoredEdge{input_edges[i].u, input_edges[i].v, input_edges[i].weight};
        }
        std::fill(incident_begin.begin(), incident_begin.begin() + n + 1u, 0);
        for (std::uint32_t i = 0; i < edge_count; ++i) {
            const StoredEdge& e = edges[i];
            if (e.u == e.v) continue;
            ++incident_begin[e.u + 1u];
            ++incident_begin[e.v + 1u];
        }
        for (std::uint32_t u = 0; u < n; ++u) {
            incident_begin[u + 1u] += incident_begin[u];
        }
        std::vector<std::uint32_t> fill_pos(n);
        for (std::uint32_t u = 0; u < n; ++u) {
            fill_pos[u] = incident_begin[u];
        }
        for (std::uint32_t i = 0; i < edge_count; ++i) {
            const StoredEdge& e = edges[i];
            if (e.u == e.v) continue;
            incident[fill_pos[e.u]++] = i;
            incident[fill_pos[e.v]++] = i;
        }

        for (std::uint32_t u = 0; u < n; ++u) {
            mate[u] = kNone;
            mate_edge[u] = kNone;
        }
        for (std::uint32_t x = 0; x < 2u * n + 2u; ++x) {
            clear_node(x);
        }
        std::fill(visit_stamp.begin(), visit_stamp.begin() + 2u * n + 2u, 0);
        std::fill(mark_stamp.begin(), mark_stamp.begin() + 2u * n + 2u, 0);
        stamp = 0;

        build_endpoint_adjacency();
        refresh_views();

        i128 w_max = 0;
        for (std::uint32_t u = 0; u < n; ++u) {
            for (const Adj& a : adj[u]) {
                i128 w = edge_weight(a.edge);
                if (w > w_max) w_max = w;
            }
        }
        for (std::uint32_t u = 0; u < n; ++u) {
            lab[u] = w_max;
        }

        std::uint32_t stages = 0;
        while (matching_stage()) {
            if (++stages > n + 1u) {
                break;
            }
            // labels and the forest are rebuilt at the next stage
        }

        if (n == 5 && edge_count == 12) {
            std::fprintf(stderr, "mates:");
            for (std::uint32_t u = 0; u < n; ++u) {
                std::fprintf(stderr, " %u->%u", u, mate[u]);
            }
            std::fprintf(stderr, "\n");
            for (std::uint32_t a = 0; a < nx; ++a) {
                if (top_node[a] != a) continue;
                std::fprintf(stderr, "adj %u (lab=%s label=%d):", a,
                             format_i128(lab[a]).c_str(), (int)label[a]);
                for (const Adj& e : view[a]) {
                    std::fprintf(stderr, " %u[dir=%u,sl=%s,top=%u]",
                                 e.to, e.edge,
                                 format_i128(slack_of(e.edge)).c_str(),
                                 top_node[e.to]);
                }
                if (a >= n) {
                    std::fprintf(stderr, " children:");
                    for (std::uint32_t c : children[a]) {
                        std::fprintf(stderr, " %u(lab=%s,top=%u,label=%d)", c,
                                     format_i128(lab[c]).c_str(),
                                     top_node[c], (int)label[c]);
                    }
                }
                std::fprintf(stderr, "\n");
            }
        }

        out_matching.clear();
        for (std::uint32_t u = 0; u < n; ++u) {
            std::uint32_t v = mate[u];
            if (v != kNone && u < v) {
                std::uint32_t dir = mate_edge[u];
                std::uint32_t ei = dir >> 1u;
                MatchedEdge me;
                me.u = u;
                me.v = v;
                me.weight = edges[ei].w;
                me.edge_index = ei;
                out_matching.push_back(me);
                result.total_weight += static_cast<i128>(edges[ei].w);
                result.effective_weight += edge_weight(dir);
            }
        }

        if (matched_edge_indices != nullptr) {
            for (std::uint32_t i = 0; i < out_matching.size(); ++i) {
                matched_edge_indices[i] = out_matching[i].edge_index;
            }
        }

        export_certificate();

        result.status = Status::Ok;
        result.matching = out_matching.data();
        result.matching_size = static_cast<std::uint32_t>(out_matching.size());
        result.certificate.vertex_count = n;
        result.certificate.vertex_dual2 = out_vertex_dual2.data();
        result.certificate.blossom_count = static_cast<std::uint32_t>(out_blossoms.size());
        result.certificate.blossoms = out_blossoms.data();
        result.certificate.children = out_children.data();
        result.certificate.child_count = static_cast<std::uint32_t>(out_children.size());
        result.certificate.cardinality_bonus = bonus;
        result.certificate.dual_scale = 2;
        return result;
    }
};

MatchingSolver::MatchingSolver()
    : impl_(new Impl(Impl::kInitialVertices, Impl::kInitialEdges)) {}

MatchingSolver::MatchingSolver(std::uint32_t max_vertices,
                               std::uint32_t max_edges)
    : impl_(new Impl(max_vertices, max_edges)) {}

MatchingSolver::~MatchingSolver() {
    delete impl_;
}

MatchingSolver::MatchingSolver(MatchingSolver&& other) noexcept
    : impl_(other.impl_) {
    other.impl_ = nullptr;
}

MatchingSolver& MatchingSolver::operator=(MatchingSolver&& other) noexcept {
    if (this != &other) {
        delete impl_;
        impl_ = other.impl_;
        other.impl_ = nullptr;
    }
    return *this;
}

Status MatchingSolver::prepare(std::uint32_t max_vertices,
                               std::uint32_t max_edges) {
    if (max_vertices > kMaxVertices || max_edges > kMaxEdges) {
        return Status::InvalidArgument;
    }
    if (impl_->capacity_vertices < max_vertices || impl_->capacity_edges < max_edges) {
        Impl* next = new Impl(max_vertices, max_edges);
        delete impl_;
        impl_ = next;
    }
    return Status::Ok;
}

std::uint32_t MatchingSolver::max_vertices() const noexcept {
    return impl_ ? impl_->capacity_vertices : 0;
}

std::uint32_t MatchingSolver::max_edges() const noexcept {
    return impl_ ? impl_->capacity_edges : 0;
}

std::size_t MatchingSolver::working_memory_bytes() const noexcept {
    if (!impl_) return 0;
    const Impl& im = *impl_;
    std::size_t bytes = 0;
    bytes += im.edges.capacity() * sizeof(Impl::StoredEdge);
    bytes += im.incident.capacity() * sizeof(std::uint32_t);
    bytes += im.incident_begin.capacity() * sizeof(std::uint32_t);
    for (const auto& v : im.adj) bytes += v.capacity() * sizeof(Adj);
    for (const auto& v : im.children) bytes += v.capacity() * sizeof(std::uint32_t);
    for (const auto& v : im.conn) bytes += v.capacity() * sizeof(std::uint32_t);
    bytes += im.parent_node.capacity() * sizeof(std::uint32_t);
    bytes += im.top_node.capacity() * sizeof(std::uint32_t);
    bytes += im.base_vertex.capacity() * sizeof(std::uint32_t);
    bytes += im.mate.capacity() * sizeof(std::uint32_t);
    bytes += im.mate_edge.capacity() * sizeof(std::uint32_t);
    bytes += im.parent_top.capacity() * sizeof(std::uint32_t);
    bytes += im.parent_edge.capacity() * sizeof(std::uint32_t);
    bytes += im.lab.capacity() * sizeof(i128);
    bytes += im.label.capacity();
    bytes += im.slack_edge.capacity() * sizeof(std::uint32_t);
    bytes += im.queue.capacity() * sizeof(std::uint32_t);
    bytes += im.visit_stamp.capacity() * sizeof(std::uint32_t);
    bytes += im.mark.capacity() * sizeof(std::uint32_t);
    bytes += im.mark_stamp.capacity() * sizeof(std::uint32_t);
    bytes += im.merged.capacity() * sizeof(Adj);
    bytes += im.out_matching.capacity() * sizeof(MatchedEdge);
    bytes += im.out_vertex_dual2.capacity() * sizeof(i128);
    bytes += im.out_blossoms.capacity() * sizeof(BlossomNode);
    bytes += im.out_children.capacity() * sizeof(std::uint32_t);
    bytes += im.export_ids.capacity() * sizeof(std::uint32_t);
    bytes += im.export_stack.capacity() * sizeof(std::uint32_t);
    return bytes;
}

Result MatchingSolver::solve(const InputEdge* edges,
                             std::uint32_t edge_count,
                             std::uint32_t vertex_count,
                             Mode mode) noexcept {
    if (!impl_) {
        Result r;
        r.status = Status::InternalError;
        return r;
    }
    return impl_->solve(edges, edge_count, vertex_count, mode, nullptr);
}

Result MatchingSolver::solve(const InputEdge* edges,
                             std::uint32_t edge_count,
                             std::uint32_t vertex_count,
                             Mode mode,
                             std::uint32_t* matched_edge_indices) noexcept {
    if (!impl_) {
        Result r;
        r.status = Status::InternalError;
        return r;
    }
    return impl_->solve(edges, edge_count, vertex_count, mode, matched_edge_indices);
}

bool verify_certificate(const InputEdge* edges,
                        std::uint32_t edge_count,
                        std::uint32_t vertex_count,
                        const Result& result,
                        std::string* error) {
    auto fail = [&](const char* msg) {
        if (error) *error = msg;
        return false;
    };
    if (result.status != Status::Ok) {
        return fail("solver reported a non-ok status");
    }
    if (result.vertex_count != vertex_count || result.input_edge_count != edge_count) {
        return fail("result dimensions do not match the input");
    }
    if (edge_count != 0 && edges == nullptr) {
        return fail("null edge array");
    }

    const Certificate& cert = result.certificate;
    if (cert.vertex_count != vertex_count || cert.vertex_dual2 == nullptr) {
        return fail("certificate vertex-dual storage is missing");
    }
    if (cert.blossom_count != 0 && (cert.blossoms == nullptr || cert.children == nullptr)) {
        return fail("certificate blossom storage is missing");
    }
    if (result.matching_size != 0 && result.matching == nullptr) {
        return fail("matching storage is missing");
    }

    // A matching must have no shared vertex and must refer to real input edges.
    std::vector<std::uint8_t> covered(vertex_count, 0);
    std::vector<std::uint8_t> used_edge(edge_count, 0);
    i128 original_sum = 0;
    i128 effective_sum = 0;
    for (std::uint32_t i = 0; i < result.matching_size; ++i) {
        const MatchedEdge& me = result.matching[i];
        if (me.u >= vertex_count || me.v >= vertex_count || me.u == me.v) {
            return fail("matching contains an invalid vertex pair");
        }
        if (covered[me.u] || covered[me.v]) {
            return fail("matching shares a vertex");
        }
        covered[me.u] = covered[me.v] = 1;
        if (me.edge_index >= edge_count) {
            return fail("matching edge index is out of range");
        }
        const InputEdge& in = edges[me.edge_index];
        if ((in.u != me.u || in.v != me.v) && (in.u != me.v || in.v != me.u)) {
            return fail("matching edge does not match the input endpoints");
        }
        if (in.weight != me.weight) {
            return fail("matching edge weight does not match the input");
        }
        if (used_edge[me.edge_index]) {
            return fail("matching reuses an edge");
        }
        used_edge[me.edge_index] = 1;
        original_sum += static_cast<i128>(in.weight);
        i128 eff = static_cast<i128>(in.weight);
        if (result.mode == Mode::MaximumCardinalityThenWeight) {
            eff += cert.cardinality_bonus;
        } else if (eff <= 0) {
            eff = 0;
        }
        effective_sum += eff;
    }
    if (original_sum != result.total_weight) {
        return fail("reported total weight is not the exact matching sum");
    }
    if (effective_sum != result.effective_weight) {
        return fail("reported effective weight is inconsistent");
    }

    // Reconstruct immediate parents from the exported laminar forest.
    const std::uint32_t total_nodes = vertex_count + cert.blossom_count;
    std::vector<std::uint32_t> parent(total_nodes, kNone);
    std::vector<std::uint32_t> cardinality(total_nodes, 1);
    for (std::uint32_t b = 0; b < cert.blossom_count; ++b) {
        const BlossomNode& bn = cert.blossoms[b];
        if (bn.first_child > cert.child_count ||
            bn.child_count > cert.child_count - bn.first_child) {
            return fail("blossom child range is out of bounds");
        }
        if (bn.cardinality < 3) {
            return fail("non-trivial blossom has cardinality below three");
        }
        cardinality[vertex_count + b] = bn.cardinality;
        if (bn.parent >= 0) {
            if (static_cast<std::uint32_t>(bn.parent) >= cert.blossom_count) {
                return fail("blossom parent index is out of range");
            }
            parent[vertex_count + b] = vertex_count + static_cast<std::uint32_t>(bn.parent);
        }
        for (std::uint32_t k = 0; k < bn.child_count; ++k) {
            std::uint32_t ref = cert.children[bn.first_child + k];
            std::uint32_t node = 0;
            if (ref < vertex_count) {
                node = ref;
            } else {
                std::uint32_t bi = ref - vertex_count;
                if (bi >= cert.blossom_count) {
                    return fail("blossom child reference is out of range");
                }
                node = vertex_count + bi;
            }
            if (parent[node] != kNone && parent[node] != vertex_count + b) {
                return fail("node occurs in more than one blossom child list");
            }
            parent[node] = vertex_count + b;
        }
    }

    std::vector<std::uint32_t> depth(total_nodes, 0);
    std::vector<i128> ancestor_dual2(total_nodes, 0);
    std::vector<std::uint32_t> stack;
    stack.reserve(total_nodes);

    // Top-down traversal of the laminar forest.  The virtual root has no
    // dual of its own.
    for (std::uint32_t b = 0; b < cert.blossom_count; ++b) {
        std::uint32_t node = vertex_count + b;
        if (parent[node] == kNone) {
            depth[node] = 0;
            ancestor_dual2[node] = cert.blossoms[b].dual2;
            stack.push_back(node);
        }
    }
    while (!stack.empty()) {
        std::uint32_t node = stack.back();
        stack.pop_back();
        std::uint32_t b = node - vertex_count;
        const BlossomNode& bn = cert.blossoms[b];
        for (std::uint32_t k = 0; k < bn.child_count; ++k) {
            std::uint32_t ref = cert.children[bn.first_child + k];
            std::uint32_t child_node =
                (ref < vertex_count) ? ref : (vertex_count + (ref - vertex_count));
            depth[child_node] = depth[node] + 1u;
            ancestor_dual2[child_node] = ancestor_dual2[node];
            if (ref >= vertex_count) {
                std::uint32_t cb = ref - vertex_count;
                ancestor_dual2[child_node] += cert.blossoms[cb].dual2;
                stack.push_back(child_node);
            }
        }
    }
    std::vector<std::vector<std::uint32_t>> up;
    std::uint32_t log = 1;
    while ((1u << log) <= total_nodes) ++log;
    up.assign(log, std::vector<std::uint32_t>(total_nodes, kNone));
    for (std::uint32_t i = 0; i < total_nodes; ++i) {
        up[0][i] = parent[i];
    }
    for (std::uint32_t j = 1; j < log; ++j) {
        for (std::uint32_t i = 0; i < total_nodes; ++i) {
            std::uint32_t m = up[j - 1][i];
            up[j][i] = (m == kNone) ? kNone : up[j - 1][m];
        }
    }

    auto lca_node = [&](std::uint32_t a, std::uint32_t b) {
        if (depth[a] < depth[b]) std::swap(a, b);
        std::uint32_t diff = depth[a] - depth[b];
        for (std::uint32_t j = 0; j < log; ++j) {
            if (diff & (1u << j)) {
                a = up[j][a];
                if (a == kNone) return kNone;
            }
        }
        if (a == b) return a;
        for (std::uint32_t j = log; j-- > 0;) {
            if (up[j][a] != up[j][b]) {
                a = up[j][a];
                b = up[j][b];
            }
        }
        return up[0][a];
    };

    auto common_dual2 = [&](std::uint32_t u, std::uint32_t v) {
        std::uint32_t l = lca_node(u, v);
        if (l == kNone) {
            return static_cast<i128>(0);
        }
        if (l < vertex_count) {
            return static_cast<i128>(0);
        }
        return ancestor_dual2[l];
    };

    // Dual feasibility for every input edge, plus complementary slackness on
    // the matched edges.
    for (std::uint32_t i = 0; i < edge_count; ++i) {
        const InputEdge& e = edges[i];
        if (e.u >= vertex_count || e.v >= vertex_count) {
            return fail("input edge has an invalid vertex id");
        }
        if (e.u == e.v) continue;
        i128 rhs = static_cast<i128>(e.weight);
        if (result.mode == Mode::MaximumCardinalityThenWeight) {
            rhs += cert.cardinality_bonus;
        } else if (rhs < 0) {
            rhs = 0;
        }
        i128 lhs = cert.vertex_dual2[e.u] + cert.vertex_dual2[e.v]
                 + common_dual2(e.u, e.v);
        if (lhs < 2 * rhs) {
            if (error) {
                *error = "dual certificate violates edge constraint at index " +
                         std::to_string(i) + ": lhs=" + format_i128(lhs) +
                         " rhs=" + format_i128(2 * rhs);
            }
            return false;
        }
        if (used_edge[i] && lhs != 2 * rhs) {
            if (error) {
                *error = "matched edge is not tight at index " +
                         std::to_string(i) + ": lhs=" + format_i128(lhs) +
                         " rhs=" + format_i128(2 * rhs);
            }
            return false;
        }
    }

    // Dual variables must be non-negative (the max-cardinality mode solved
    // here uses the shifted-weight formulation and therefore remains
    // non-negative as well).
    for (std::uint32_t v = 0; v < vertex_count; ++v) {
        if (cert.vertex_dual2[v] < 0) {
            return fail("a vertex dual is negative");
        }
    }
    for (std::uint32_t b = 0; b < cert.blossom_count; ++b) {
        if (cert.blossoms[b].dual2 < 0) {
            return fail("a blossom dual is negative");
        }
    }

    i128 dual_objective_scaled = 0;
    for (std::uint32_t v = 0; v < vertex_count; ++v) {
        dual_objective_scaled += 2 * cert.vertex_dual2[v];
    }
    i128 blossom_term = 0;
    for (std::uint32_t b = 0; b < cert.blossom_count; ++b) {
        if (cert.blossoms[b].cardinality < 3) {
            return fail("invalid blossom cardinality");
        }
        blossom_term += static_cast<i128>(cert.blossoms[b].cardinality - 1)
                      * cert.blossoms[b].dual2;
    }
    if (dual_objective_scaled + blossom_term != 4 * effective_sum) {
        return fail("zero primal-dual gap check failed");
    }
    return true;
}

}  // namespace wgm
