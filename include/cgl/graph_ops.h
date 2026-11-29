// cgl::graph_ops - Out-of-line but header-only inline implementations of the
// Graph/Node helpers plus structural cloning.
#ifndef CGL_GRAPH_OPS_H
#define CGL_GRAPH_OPS_H

#include <algorithm>
#include <utility>

#include "cgl/types.h"

namespace cgl {

inline const char* StatusName(Status s) noexcept {
    switch (s) {
        case Status::Ok: return "OK";
        case Status::InvalidArgument: return "INVALID_ARGUMENT";
        case Status::NotCapturing: return "NOT_CAPTURING";
        case Status::EventNotRecorded: return "EVENT_NOT_RECORDED";
        case Status::CycleDetected: return "CYCLE_DETECTED";
        case Status::DanglingForkStream: return "DANGLING_FORK_STREAM";
        case Status::TopologyChanged: return "TOPOLOGY_CHANGED";
        case Status::IterationLimit: return "ITERATION_LIMIT";
        case Status::ExecutorError: return "EXECUTOR_ERROR";
    }
    return "UNKNOWN";
}

inline bool Graph::HasEdge(NodeId from, NodeId to) const {
    if (from >= succs.size() || to >= succs.size()) return false;
    return std::binary_search(succs[from].begin(), succs[from].end(), to);
}

inline bool Graph::AddEdge(NodeId from, NodeId to) {
    if (from >= nodes.size() || to >= nodes.size() || from == to) return false;
    auto& out = succs[from];
    auto it = std::lower_bound(out.begin(), out.end(), to);
    if (it != out.end() && *it == to) return false;
    out.insert(it, to);
    auto& in = preds[to];
    in.insert(std::lower_bound(in.begin(), in.end(), from), from);
    return true;
}

inline std::size_t Graph::EdgeCount() const noexcept {
    std::size_t count = 0;
    for (const auto& out : succs) count += out.size();
    return count;
}

namespace detail {

inline void CloneInto(const Graph& src, Graph& dst) {
    dst.nodes.clear();
    dst.preds.clear();
    dst.succs.clear();
    dst.nodes.reserve(src.nodes.size());
    dst.preds.resize(src.nodes.size());
    dst.succs.resize(src.nodes.size());
    for (const Node& n : src.nodes) {
        Node copy = n;
        copy.work = nullptr;  // execution-only state is never cloned
        if (n.type == NodeType::Conditional && n.cond.body) {
            copy.cond.body = std::make_shared<Graph>();
            CloneInto(*n.cond.body, *copy.cond.body);
        }
        copy.id = static_cast<NodeId>(dst.nodes.size());
        dst.nodes.push_back(std::move(copy));
    }
    for (NodeId i = 0; i < static_cast<NodeId>(src.nodes.size()); ++i) {
        dst.preds[i] = src.preds[i];
        dst.succs[i] = src.succs[i];
    }
}

}  // namespace detail

inline std::shared_ptr<Graph> CloneGraph(const Graph& src) {
    auto out = std::make_shared<Graph>();
    detail::CloneInto(src, *out);
    return out;
}

}  // namespace cgl

#endif  // CGL_GRAPH_OPS_H
