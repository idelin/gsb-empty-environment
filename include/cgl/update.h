// cgl::update - GraphExecUpdate style hot update.
//
// Two graph instantiations are topologically isomorphic when they share node
// count, per-node (type, stream, descriptor), degree signature and adjacency
// structure. On isomorphism only kernel parameters / memcpy addresses are
// refreshed in place (zero rebuild). Otherwise the precise node/edge changes
// are diagnosed and TOPOLOGY_CHANGED is returned.
#ifndef CGL_UPDATE_H
#define CGL_UPDATE_H

#include <algorithm>
#include <sstream>

#include "cgl/executor.h"

namespace cgl {

enum class DiffKind : uint8_t {
    NodeAdded = 0,
    NodeRemoved = 1,
    NodeTypeChanged = 2,
    EdgeAdded = 3,
    EdgeRemoved = 4,
    ConditionalBodyChanged = 5,
    NodeStreamChanged = 6,
};

struct ChangeDetail {
    DiffKind kind;
    NodeId a = kInvalidNode;
    NodeId b = kInvalidNode;
    std::string detail;
};

struct UpdateResult {
    StatusError error;
    bool isomorphic = false;
    // Populated on success: parameters/addresses that changed (allowed).
    std::vector<NodeId> parameterChangedNodes;
    // Populated on rejection: exact structural differences.
    std::vector<ChangeDetail> changes;
};

namespace detail {

inline bool SameDescriptor(const Node& x, const Node& y) {
    if (x.type != y.type) return false;
    switch (x.type) {
        case NodeType::Kernel:
            return x.kernel == y.kernel;
        case NodeType::Memcpy:
            return x.memcpy == y.memcpy;
        case NodeType::EventRecord:
        case NodeType::EventWait:
            return x.event == y.event;
        case NodeType::Conditional:
            // Body topology is validated separately with diagnostics; a
            // descriptor-level mismatch here would confuse the bijection
            // search, so only the condition kind participates in signatures.
            return x.cond.kind == y.cond.kind;
    }
    return false;
}

inline bool SameStructuralNode(const Node& x, const Node& y,
                               const Graph& gx, const Graph& gy) {
    return x.type == y.type && x.stream == y.stream &&
           gx.preds[x.id].size() == gy.preds[y.id].size() &&
           gx.succs[x.id].size() == gy.succs[y.id].size() &&
           SameDescriptor(x, y);
}

// Isomorphism via signature pruning + backtracking on the node bijection.
inline bool IsomorphicDfs(const Graph& a, const Graph& b,
                          std::vector<NodeId>& mapAtoB,
                          std::vector<char>& usedB, NodeId depth) {
    if (depth == a.nodes.size()) return true;
    for (NodeId cand = 0; cand < b.nodes.size(); ++cand) {
        if (usedB[cand]) continue;
        if (!SameStructuralNode(a.nodes[depth], b.nodes[cand], a, b)) continue;
        bool adjacencyOk = true;
        for (NodeId pa : a.preds[depth]) {
            NodeId mapped = mapAtoB[pa];
            if (mapped != kInvalidNode) {
                if (std::find(b.preds[cand].begin(), b.preds[cand].end(),
                              mapped) == b.preds[cand].end()) {
                    adjacencyOk = false;
                    break;
                }
            }
        }
        if (!adjacencyOk) continue;
        for (NodeId sa : a.succs[depth]) {
            NodeId mapped = mapAtoB[sa];
            if (mapped != kInvalidNode &&
                std::find(b.succs[cand].begin(), b.succs[cand].end(),
                          mapped) == b.succs[cand].end()) {
                adjacencyOk = false;
                break;
            }
        }
        if (!adjacencyOk) continue;
        mapAtoB[depth] = cand;
        usedB[cand] = 1;
        if (IsomorphicDfs(a, b, mapAtoB, usedB, depth + 1)) return true;
        usedB[cand] = 0;
        mapAtoB[depth] = kInvalidNode;
    }
    return false;
}

}  // namespace detail

// Structural isomorphism check (node ids are remapped; descriptors must match
// for the topology-level check). For hot update, use GraphExecUpdate which
// treats descriptor-only differences as allowed parameter changes.
inline bool Isomorphic(const Graph& a, const Graph& b) {
    if (a.nodes.size() != b.nodes.size()) return false;
    std::vector<NodeId> map(a.nodes.size(), kInvalidNode);
    std::vector<char> used(b.nodes.size(), 0);
    return detail::IsomorphicDfs(a, b, map, used, 0);
}

namespace detail {

// Index-based diagnostics: aligned node ids make the reported diffs exact and
// reproducible for capture-session comparisons.
inline std::vector<ChangeDetail> Diagnose(const Graph& oldG,
                                          const Graph& newG) {
    std::vector<ChangeDetail> out;
    const std::size_t oldN = oldG.nodes.size();
    const std::size_t newN = newG.nodes.size();
    for (std::size_t i = 0; i < std::max(oldN, newN); ++i) {
        if (i >= oldN) {
            out.push_back({DiffKind::NodeAdded, kInvalidNode,
                           static_cast<NodeId>(i), "new node at index"});
            continue;
        }
        if (i >= newN) {
            out.push_back({DiffKind::NodeRemoved, static_cast<NodeId>(i),
                           kInvalidNode, "node removed at index"});
            continue;
        }
        const Node& x = oldG.nodes[i];
        const Node& y = newG.nodes[i];
        if (x.type != y.type) {
            std::ostringstream oss;
            oss << "node " << i << " type changed";
            out.push_back({DiffKind::NodeTypeChanged, x.id, y.id,
                           oss.str()});
        }
        if (x.stream != y.stream) {
            std::ostringstream oss;
            oss << "node " << i << " moved from stream " << x.stream
                << " to stream " << y.stream;
            out.push_back({DiffKind::NodeStreamChanged, x.id, y.id,
                           oss.str()});
        }
        if (x.type == NodeType::Conditional &&
            y.type == NodeType::Conditional) {
            bool bodySame =
                (!x.cond.body && !y.cond.body) ||
                (x.cond.body && y.cond.body &&
                 Isomorphic(*x.cond.body, *y.cond.body));
            if (!bodySame) {
                std::ostringstream oss;
                oss << "conditional body of node " << i
                    << " changed topology";
                out.push_back({DiffKind::ConditionalBodyChanged, x.id, y.id,
                               oss.str()});
            }
        }
    }
    const std::size_t common = std::min(oldN, newN);
    for (std::size_t u = 0; u < common; ++u) {
        for (std::size_t v = 0; v < common; ++v) {
            const bool oldEdge = oldG.HasEdge(static_cast<NodeId>(u),
                                               static_cast<NodeId>(v));
            const bool newEdge = newG.HasEdge(static_cast<NodeId>(u),
                                               static_cast<NodeId>(v));
            if (oldEdge && !newEdge) {
                std::ostringstream oss;
                oss << "edge " << u << "->" << v << " removed";
                out.push_back({DiffKind::EdgeRemoved, static_cast<NodeId>(u),
                               static_cast<NodeId>(v), oss.str()});
            } else if (!oldEdge && newEdge) {
                std::ostringstream oss;
                oss << "edge " << u << "->" << v << " added";
                out.push_back({DiffKind::EdgeAdded, static_cast<NodeId>(u),
                               static_cast<NodeId>(v), oss.str()});
            }
        }
    }
    return out;
}

// Isomorphism that ignores descriptor values (only type/stream/degrees/edges
// matter), so parameter-only updates are still accepted as in-place updates.
inline bool TopologyIsomorphicParamsFlexible(const Graph& a,
                                             const Graph& b) {
    if (a.nodes.size() != b.nodes.size()) return false;
    Graph strippedA = a;
    Graph strippedB = b;
    auto strip = [](Graph& g) {
        for (Node& n : g.nodes) {
            n.kernel = KernelDesc{};
            n.memcpy = MemcpyDesc{};
            n.work = nullptr;
            if (n.type == NodeType::Conditional) {
                n.cond.predicate = nullptr;
                if (n.cond.body) {
                    // Bodies are compared separately with diagnostics.
                    n.cond.body = std::make_shared<Graph>();
                }
            }
        }
    };
    strip(strippedA);
    strip(strippedB);
    return Isomorphic(strippedA, strippedB);
}

}  // namespace detail

namespace detail {

// Recursively refresh kernel/memcpy parameters inside aligned conditional
// bodies. Topology was already proven (params-flexible) isomorphic.
inline void RefreshParameters(Graph& running, const Graph& updated,
                              std::vector<NodeId>& changed) {
    for (std::size_t i = 0; i < running.nodes.size(); ++i) {
        Node& dst = running.nodes[i];
        const Node& src = updated.nodes[i];
        if (dst.type == NodeType::Kernel && !(dst.kernel == src.kernel)) {
            dst.kernel = src.kernel;
            changed.push_back(dst.id);
        } else if (dst.type == NodeType::Memcpy &&
                   !(dst.memcpy == src.memcpy)) {
            dst.memcpy = src.memcpy;
            changed.push_back(dst.id);
        } else if (dst.type == NodeType::Conditional &&
                   src.type == NodeType::Conditional && dst.cond.body &&
                   src.cond.body) {
            RefreshParameters(*dst.cond.body, *src.cond.body, changed);
        }
    }
}

}  // namespace detail

// Hot update: mutates running in place when topology is unchanged. Kernel
// arguments and memcpy addresses are considered parameters and are refreshed
// even when they differ. Node type / stream / edge / conditional-body changes
// yield TOPOLOGY_CHANGED with an exact diagnostic list.
inline UpdateResult GraphExecUpdate(Graph& running, const Graph& updated) {
    UpdateResult res;
    if (running.nodes.size() != updated.nodes.size()) {
        res.error = {Status::TopologyChanged,
                     "node count differs; rebuild required"};
        res.changes = detail::Diagnose(running, updated);
        return res;
    }
    if (!detail::TopologyIsomorphicParamsFlexible(running, updated)) {
        res.error = {Status::TopologyChanged,
                     "node types, streams or dependency edges differ"};
        res.changes = detail::Diagnose(running, updated);
        return res;
    }
    for (std::size_t i = 0; i < running.nodes.size(); ++i) {
        Node& dst = running.nodes[i];
        const Node& src = updated.nodes[i];
        if (dst.type == NodeType::Conditional &&
            src.type == NodeType::Conditional && dst.cond.body &&
            src.cond.body &&
            !detail::TopologyIsomorphicParamsFlexible(*dst.cond.body,
                                                       *src.cond.body)) {
            res.error = {Status::TopologyChanged,
                         "conditional body topology differs"};
            res.changes = detail::Diagnose(running, updated);
            return res;
        }
    }
    detail::RefreshParameters(running, updated,
                              res.parameterChangedNodes);
    res.isomorphic = true;
    return res;
}

}  // namespace cgl

#endif  // CGL_UPDATE_H
