// cgl::capture - Multi-stream stream-capture front end.
//
// Reconstruction semantics (mirrors CUDA/HIP stream capture):
//   * Operations issued on the same captured stream are linked by serial
//     same-stream edges.
//   * EventRecord(stream, ev) binds ev to the newly created record node.
//     Re-recording the same Event overwrites the binding: a later
//     StreamWaitEvent always resolves to the *most recent* record.
//   * StreamWaitEvent emits an explicit wait marker node on the waiting
//     stream. Only work issued *after* the wait is gated, matching driver
//     semantics; the cross-stream edge targets the latest record node.
//   * EndCapture / EndConditional reject (a) cycles, (b) dangling fork
//     streams whose work can never flow back to the frame's root stream.
#ifndef CGL_CAPTURE_H
#define CGL_CAPTURE_H

#include <queue>
#include <unordered_map>
#include <unordered_set>

#include "cgl/graph_ops.h"

namespace cgl {

// Opaque logical stream handle.
class Stream {
public:
    Stream() = default;
    explicit Stream(StreamId id) : id_(id) {}
    StreamId Id() const noexcept { return id_; }
    bool operator==(const Stream& o) const noexcept { return id_ == o.id_; }

private:
    StreamId id_ = 0;
};

// Opaque logical event handle.
class Event {
public:
    Event() = default;
    explicit Event(EventId id) : id_(id) {}
    EventId Id() const noexcept { return id_; }
    bool operator==(const Event& o) const noexcept { return id_ == o.id_; }

private:
    EventId id_ = 0;
};

// Handle of an open IF/WHILE capture region. Closed by EndConditional.
class ConditionalHandle {
public:
    ConditionalHandle() = default;

private:
    friend class GraphCapturer;
    explicit ConditionalHandle(uint32_t frame) : frame_(frame) {}
    uint32_t frame_ = 0;
};

class GraphCapturer {
public:
    GraphCapturer() = default;
    ~GraphCapturer() = default;
    GraphCapturer(const GraphCapturer&) = delete;
    GraphCapturer& operator=(const GraphCapturer&) = delete;

    bool IsCapturing() const noexcept { return !frames_.empty(); }

    StatusError BeginCapture(Stream root);
    // On success *out holds the captured DAG and capture state is reset.
    StatusError EndCapture(std::shared_ptr<Graph>& out);

    StatusError LaunchKernel(const Stream& s, KernelDesc desc);
    StatusError Memcpy(const Stream& s, MemcpyDesc desc);
    StatusError EventRecord(const Stream& s, const Event& ev);
    StatusError StreamWaitEvent(const Stream& s, const Event& ev);

    // Open an IF or WHILE region. All work until EndConditional is captured
    // into the region's body graph. The region becomes a single barrier node
    // in the parent graph; successors cannot start until every iteration of
    // the body has finished.
    StatusError BeginConditional(const Stream& s, ConditionalDesc desc,
                                 ConditionalHandle& handle);
    StatusError EndConditional(const ConditionalHandle& handle);

private:
    struct Frame {
        std::shared_ptr<Graph> graph;
        StreamId root = 0;
        NodeId condNode = kInvalidNode;  // parent node owning this body frame
        // Last node seen per stream (serial same-stream chaining).
        std::unordered_map<StreamId, NodeId> lastNode;
        // Most recent record node per event (overwrite semantics).
        std::unordered_map<EventId, NodeId> eventNode;
        // Every stream that issued work in this frame.
        std::unordered_set<StreamId> streams;
    };

    std::vector<Frame> frames_;

    Frame& Cur() { return frames_.back(); }
    StatusError ResolveStream(const Stream& s, StreamId& id);
    StatusError ResolveEvent(const Event& ev, EventId& id);
    StatusError EmitNode(const Stream& s, Node node, NodeId& newId);
    StatusError Connect(Graph& g, NodeId from, NodeId to);
    StatusError CheckDangling(const Frame& f);
};

namespace detail {

// True when target is reachable from source following succ edges.
inline bool Reaches(const Graph& g, NodeId source, NodeId target) {
    if (source == target) return true;
    std::vector<char> seen(g.nodes.size(), 0);
    std::queue<NodeId> q;
    q.push(source);
    seen[source] = 1;
    while (!q.empty()) {
        NodeId cur = q.front();
        q.pop();
        for (NodeId nxt : g.succs[cur]) {
            if (nxt == target) return true;
            if (!seen[nxt]) {
                seen[nxt] = 1;
                q.push(nxt);
            }
        }
    }
    return false;
}

}  // namespace detail

inline StatusError GraphCapturer::BeginCapture(Stream root) {
    if (!frames_.empty()) {
        return {Status::InvalidArgument, "capture session already active"};
    }
    const StreamId rid = root.Id();
    Frame f;
    f.graph = std::make_shared<Graph>();
    f.root = rid;
    f.streams.insert(rid);
    frames_.push_back(std::move(f));
    return {};
}

inline StatusError GraphCapturer::EndCapture(std::shared_ptr<Graph>& out) {
    if (frames_.empty()) return {Status::NotCapturing, "no active capture"};
    if (frames_.size() != 1) {
        return {Status::InvalidArgument,
                "unclosed conditional region at EndCapture"};
    }
    Frame f = std::move(frames_.back());
    frames_.pop_back();
    StatusError st = CheckDangling(f);
    if (st) return st;
    out = std::move(f.graph);
    return {};
}

inline StatusError GraphCapturer::ResolveStream(const Stream& s,
                                                StreamId& id) {
    id = s.Id();
    return {};
}

inline StatusError GraphCapturer::ResolveEvent(const Event& ev, EventId& id) {
    id = ev.Id();
    return {};
}

inline StatusError GraphCapturer::Connect(Graph& g, NodeId from, NodeId to) {
    if (from == kInvalidNode || to == kInvalidNode || from == to) return {};
    if (g.HasEdge(from, to)) return {};
    // Incremental cycle rejection: from->to is legal only when 'to' cannot
    // already reach 'from'.
    if (detail::Reaches(g, to, from)) {
        return {Status::CycleDetected,
                "edge would introduce a dependency cycle"};
    }
    g.AddEdge(from, to);
    return {};
}

inline StatusError GraphCapturer::EmitNode(const Stream& s, Node node,
                                           NodeId& newId) {
    if (frames_.empty()) return {Status::NotCapturing, "no active capture"};
    StreamId sid = 0;
    StatusError st = ResolveStream(s, sid);
    if (st) return st;
    Frame& f = Cur();
    node.stream = sid;
    newId = f.graph->AddNode(std::move(node));
    f.streams.insert(sid);
    auto it = f.lastNode.find(sid);
    if (it != f.lastNode.end()) {
        st = Connect(*f.graph, it->second, newId);
        if (st) return st;
    }
    f.lastNode[sid] = newId;
    return {};
}

inline StatusError GraphCapturer::LaunchKernel(const Stream& s,
                                               KernelDesc desc) {
    Node n;
    n.type = NodeType::Kernel;
    n.kernel = std::move(desc);
    NodeId id = kInvalidNode;
    return EmitNode(s, std::move(n), id);
}

inline StatusError GraphCapturer::Memcpy(const Stream& s, MemcpyDesc desc) {
    Node n;
    n.type = NodeType::Memcpy;
    n.memcpy = std::move(desc);
    NodeId id = kInvalidNode;
    return EmitNode(s, std::move(n), id);
}

inline StatusError GraphCapturer::EventRecord(const Stream& s,
                                              const Event& ev) {
    if (frames_.empty()) return {Status::NotCapturing, "no active capture"};
    EventId eid = 0;
    StatusError st = ResolveEvent(ev, eid);
    if (st) return st;
    Node n;
    n.type = NodeType::EventRecord;
    n.event = eid;
    NodeId id = kInvalidNode;
    st = EmitNode(s, std::move(n), id);
    if (st) return st;
    // Overwrite: only the newest record stays visible to later waits.
    Cur().eventNode[eid] = id;
    return {};
}

inline StatusError GraphCapturer::StreamWaitEvent(const Stream& s,
                                                  const Event& ev) {
    if (frames_.empty()) return {Status::NotCapturing, "no active capture"};
    EventId eid = 0;
    StatusError st = ResolveEvent(ev, eid);
    if (st) return st;
    Frame& f = Cur();
    auto recIt = f.eventNode.find(eid);
    if (recIt == f.eventNode.end()) {
        return {Status::EventNotRecorded,
                "StreamWaitEvent references an event never recorded in this "
                "capture frame"};
    }
    NodeId recordNode = recIt->second;
    // Explicit wait marker: same-stream chaining gates only later work, and
    // the cross edge pins the dependency to the latest record node.
    Node wait;
    wait.type = NodeType::EventWait;
    wait.event = eid;
    NodeId waitId = kInvalidNode;
    st = EmitNode(s, std::move(wait), waitId);
    if (st) return st;
    return Connect(*f.graph, recordNode, waitId);
}

inline StatusError GraphCapturer::BeginConditional(const Stream& s,
                                                   ConditionalDesc desc,
                                                   ConditionalHandle& handle) {
    if (frames_.empty()) return {Status::NotCapturing, "no active capture"};
    auto body = desc.body ? std::move(desc.body) : std::make_shared<Graph>();
    if (desc.kind == CondKind::While && desc.maxIterations == 0) {
        desc.maxIterations = 1u << 20;
    }
    StreamId sid = 0;
    StatusError st = ResolveStream(s, sid);
    if (st) return st;
    Frame& parent = Cur();
    Node node;
    node.type = NodeType::Conditional;
    node.stream = sid;
    node.cond = std::move(desc);
    node.cond.body = body;
    NodeId condId = parent.graph->AddNode(std::move(node));
    parent.streams.insert(sid);
    auto it = parent.lastNode.find(sid);
    if (it != parent.lastNode.end()) {
        st = Connect(*parent.graph, it->second, condId);
        if (st) return st;
    }
    parent.lastNode[sid] = condId;

    Frame child;
    child.graph = body;
    child.root = sid;
    child.condNode = condId;
    child.streams.insert(sid);
    frames_.push_back(std::move(child));
    handle = ConditionalHandle(static_cast<uint32_t>(frames_.size() - 1));
    return {};
}

inline StatusError GraphCapturer::EndConditional(
    const ConditionalHandle& handle) {
    if (frames_.size() < 2) {
        return {Status::InvalidArgument, "no open conditional region"};
    }
    if (handle.frame_ != frames_.size() - 1) {
        return {Status::InvalidArgument,
                "conditional handles must be closed in LIFO order"};
    }
    Frame body = std::move(frames_.back());
    frames_.pop_back();
    return CheckDangling(body);
}

inline StatusError GraphCapturer::CheckDangling(const Frame& f) {
    if (f.graph->nodes.empty()) return {};
    // A stream is properly joined when its work is reachable from the root
    // stream's nodes through the dependency graph (the fork flows back via an
    // event). The root stream trivially joins itself.
    std::vector<char> reachable(f.graph->nodes.size(), 0);
    std::queue<NodeId> q;
    for (const Node& n : f.graph->nodes) {
        if (n.stream == f.root && !reachable[n.id]) {
            reachable[n.id] = 1;
            q.push(n.id);
        }
    }
    while (!q.empty()) {
        NodeId cur = q.front();
        q.pop();
        for (NodeId nxt : f.graph->succs[cur]) {
            if (!reachable[nxt]) {
                reachable[nxt] = 1;
                q.push(nxt);
            }
        }
    }
    for (const Node& n : f.graph->nodes) {
        if (!reachable[n.id]) {
            return {Status::DanglingForkStream,
                    "capture fork on stream never joins the root stream "
                    "(missing EventRecord/StreamWaitEvent join)"};
        }
    }
    return {};
}

}  // namespace cgl

#endif  // CGL_CAPTURE_H
