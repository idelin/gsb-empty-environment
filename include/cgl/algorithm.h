// cgl::algorithm - DAG analytics, exact transitive reduction and minimum
// stream/event compilation.
#ifndef CGL_ALGORITHM_H
#define CGL_ALGORITHM_H

#include <algorithm>
#include <queue>
#include <functional>
#include <unordered_set>

#include "cgl/graph_ops.h"

namespace cgl {

using Reachability = std::vector<std::vector<char>>;

// Kahn's algorithm. Fails with CycleDetected if the graph is not a DAG; on
// success *order (when non-null) holds a topological ordering.
inline StatusError TopologicalSort(const Graph& g,
                                   std::vector<NodeId>* order = nullptr) {
    const std::size_t n = g.nodes.size();
    std::vector<std::size_t> indeg(n, 0);
    for (std::size_t i = 0; i < n; ++i) indeg[i] = g.preds[i].size();
    std::queue<NodeId> q;
    for (std::size_t i = 0; i < n; ++i) {
        if (indeg[i] == 0) q.push(static_cast<NodeId>(i));
    }
    std::vector<NodeId> local;
    local.reserve(n);
    while (!q.empty()) {
        NodeId u = q.front();
        q.pop();
        local.push_back(u);
        for (NodeId v : g.succs[u]) {
            if (--indeg[v] == 0) q.push(v);
        }
    }
    if (local.size() != n) {
        return {Status::CycleDetected, "graph contains a dependency cycle"};
    }
    if (order) *order = std::move(local);
    return {};
}

// Full transitive closure: reach[u][v] == 1 iff a directed path u ->* v.
inline Reachability ComputeReachability(const Graph& g) {
    const std::size_t n = g.nodes.size();
    Reachability reach(n, std::vector<char>(n, 0));
    for (std::size_t u = 0; u < n; ++u) {
        reach[u][u] = 1;
        std::queue<NodeId> q;
        q.push(static_cast<NodeId>(u));
        while (!q.empty()) {
            NodeId cur = q.front();
            q.pop();
            for (NodeId nxt : g.succs[cur]) {
                if (!reach[u][nxt]) {
                    reach[u][nxt] = 1;
                    q.push(nxt);
                }
            }
        }
    }
    return reach;
}

// Two graphs over the same node id space share identical reachability.
inline bool ReachabilityEquivalent(const Graph& a, const Graph& b) {
    if (a.nodes.size() != b.nodes.size()) return false;
    return ComputeReachability(a) == ComputeReachability(b);
}

// Exact transitive reduction of a DAG.
//
// For every node u, each direct successor v is explored once: anything later
// found already marked by an earlier successor is reachable through an
// alternative path, so the edge u->v is redundant and dropped.
//
// The transitive reduction of a DAG is unique, preserves reachability exactly
// and contains the minimum possible number of edges among all graphs with the
// same transitive closure (Aho, Garey, Ullman 1972).
inline std::vector<std::pair<NodeId, NodeId>> ReducedEdges(const Graph& g) {
    const std::size_t n = g.nodes.size();
    std::vector<char> marked(n, 0);
    std::vector<std::pair<NodeId, NodeId>> keep;
    for (std::size_t u = 0; u < n; ++u) {
        std::fill(marked.begin(), marked.end(), 0);
        for (NodeId v : g.succs[u]) {
            if (marked[v]) continue;  // u ->* w -> v exists: edge redundant
            keep.emplace_back(static_cast<NodeId>(u), v);
            std::queue<NodeId> q;
            q.push(v);
            marked[v] = 1;
            while (!q.empty()) {
                NodeId cur = q.front();
                q.pop();
                for (NodeId nxt : g.succs[cur]) {
                    if (!marked[nxt]) {
                        marked[nxt] = 1;
                        q.push(nxt);
                    }
                }
            }
        }
    }
    return keep;
}

// Produces a clone of src whose edge set is the transitive reduction.
inline std::shared_ptr<Graph> TransitiveReduction(const Graph& src) {
    auto out = CloneGraph(src);
    for (auto& outEdges : out->succs) outEdges.clear();
    for (auto& inEdges : out->preds) inEdges.clear();
    for (auto [u, v] : ReducedEdges(src)) out->AddEdge(u, v);
    return out;
}

// Edge-minimality check used by acceptance tests: every surviving edge must be
// indispensable - removing any one changes reachability.
inline bool IsEdgeMinimal(const Graph& g) {
    const Reachability baseline = ComputeReachability(g);
    for (std::size_t u = 0; u < g.nodes.size(); ++u) {
        for (NodeId v : g.succs[u]) {
            Graph probe = g;
            auto eraseSorted = [](std::vector<NodeId>& vec, NodeId x) {
                vec.erase(std::lower_bound(vec.begin(), vec.end(), x));
            };
            eraseSorted(probe.succs[u], v);
            eraseSorted(probe.preds[v], static_cast<NodeId>(u));
            if (ComputeReachability(probe) == baseline) return false;
        }
    }
    return true;
}

struct Chain {
    std::vector<NodeId> nodes;  // ordered by dependency, earliest first
};

namespace detail {

// Maximum bipartite matching (Kuhn augmenting paths). Left/right partitions
// are both the node set; an edge L(u)-R(v) exists when u reaches v. The
// minimum path cover of a DAG has n - |max matching| chains.
inline std::vector<NodeId> MaxBipartiteMatching(const Reachability& reach) {
    const std::size_t n = reach.size();
    std::vector<NodeId> matchR(n, kInvalidNode);
    std::vector<NodeId> seen(n, kInvalidNode);
    std::function<bool(std::size_t, std::size_t)> augment =
        [&](std::size_t u, std::size_t stamp) -> bool {
            for (std::size_t v = 0; v < n; ++v) {
                if (!reach[u][v] || u == v) continue;
                if (seen[v] == static_cast<NodeId>(stamp)) continue;
                seen[v] = static_cast<NodeId>(stamp);
                if (matchR[v] == kInvalidNode ||
                    augment(matchR[v], stamp)) {
                    matchR[v] = static_cast<NodeId>(u);
                    return true;
                }
            }
            return false;
        };
    for (std::size_t u = 0; u < n; ++u) augment(u, u);
    return matchR;  // matchR[v] = u means matched edge u -> v
}

}  // namespace detail

// Minimum chain (path) cover; every chain is a legal serial stream timeline.
inline std::vector<Chain> MinChainCover(const Graph& g) {
    const std::size_t n = g.nodes.size();
    const Reachability reach = ComputeReachability(g);
    const std::vector<NodeId> matchR = detail::MaxBipartiteMatching(reach);

    std::vector<NodeId> next(n, kInvalidNode);
    std::vector<char> hasPred(n, 0);
    for (std::size_t v = 0; v < n; ++v) {
        if (matchR[v] != kInvalidNode) {
            next[matchR[v]] = static_cast<NodeId>(v);
            hasPred[v] = 1;
        }
    }
    std::vector<Chain> chains;
    for (std::size_t start = 0; start < n; ++start) {
        if (hasPred[start]) continue;
        Chain c;
        for (NodeId cur = static_cast<NodeId>(start); cur != kInvalidNode;
             cur = next[cur]) {
            c.nodes.push_back(cur);
        }
        chains.push_back(std::move(c));
    }
    return chains;
}

struct StreamAssignment {
    uint32_t streamCount = 0;
    std::vector<uint32_t> nodeStream;  // node id -> logical stream index
};

// Minimum physical streams = width of the DAG = minimum chain cover size.
inline StreamAssignment AssignMinStreams(const Graph& g) {
    const std::vector<Chain> chains = MinChainCover(g);
    StreamAssignment sa;
    sa.streamCount = static_cast<uint32_t>(chains.size());
    sa.nodeStream.assign(g.nodes.size(), 0);
    for (std::size_t c = 0; c < chains.size(); ++c) {
        for (NodeId nid : chains[c].nodes) {
            sa.nodeStream[nid] = static_cast<uint32_t>(c);
        }
    }
    return sa;
}

struct CrossStreamSync {
    NodeId from = kInvalidNode;  // node after which the event is recorded
    NodeId to = kInvalidNode;    // node gated by the wait
    uint32_t fromStream = 0;
    uint32_t toStream = 0;
};

struct CompiledPlan {
    std::shared_ptr<Graph> graph;  // transitive-reduced DAG
    uint32_t streamCount = 0;
    std::vector<uint32_t> nodeStream;
    std::vector<CrossStreamSync> syncs;
    // One event primitive per distinct source node of a cross-stream edge; a
    // single record may be awaited by several target streams.
    uint32_t eventCount = 0;
};

// Reduce, then map to minimum streams and enumerate minimum event primitives.
inline StatusError CompilePlan(const Graph& captured, CompiledPlan& plan) {
    StatusError st = TopologicalSort(captured);
    if (st) return st;
    plan.graph = TransitiveReduction(captured);
    const StreamAssignment sa = AssignMinStreams(*plan.graph);
    plan.streamCount = sa.streamCount;
    plan.nodeStream = sa.nodeStream;
    plan.syncs.clear();
    std::unordered_set<NodeId> recordNodes;
    for (std::size_t u = 0; u < plan.graph->nodes.size(); ++u) {
        for (NodeId v : plan.graph->succs[u]) {
            const uint32_t su = plan.nodeStream[u];
            const uint32_t sv = plan.nodeStream[v];
            if (su == sv) continue;
            plan.syncs.push_back(
                {static_cast<NodeId>(u), v, su, sv});
            recordNodes.insert(static_cast<NodeId>(u));
        }
    }
    plan.eventCount = static_cast<uint32_t>(recordNodes.size());
    return {};
}

}  // namespace cgl

#endif  // CGL_ALGORITHM_H
