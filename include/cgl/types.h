// cgl::types - Core value types for the capture / compile / execute runtime.
// Pure C++17, no external dependencies.
#ifndef CGL_TYPES_H
#define CGL_TYPES_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cgl {

using NodeId = uint32_t;
using StreamId = uint64_t;
using EventId = uint64_t;

inline constexpr NodeId kInvalidNode = NodeId{0xFFFFFFFFu};

enum class NodeType : uint8_t {
    Kernel = 0,
    Memcpy = 1,
    EventRecord = 2,
    EventWait = 3,
    Conditional = 4,
};

enum class CondKind : uint8_t {
    If = 0,
    While = 1,
};

// Every API entry point returns one of these status codes instead of throwing.
enum class Status : uint8_t {
    Ok = 0,
    InvalidArgument = 1,
    NotCapturing = 2,
    EventNotRecorded = 3,
    CycleDetected = 4,
    DanglingForkStream = 5,
    TopologyChanged = 6,
    IterationLimit = 7,
    ExecutorError = 8,
};

const char* StatusName(Status s) noexcept;

struct StatusError {
    Status status = Status::Ok;
    std::string message;
    explicit operator bool() const noexcept { return status != Status::Ok; }
};

struct KernelArg {
    uint64_t value = 0;
    bool operator==(const KernelArg& o) const { return value == o.value; }
};

struct KernelDesc {
    std::string name;
    std::vector<KernelArg> args;
    bool operator==(const KernelDesc& o) const {
        return name == o.name && args == o.args;
    }
};

enum class MemcpyKind : uint8_t {
    HostToDevice = 0,
    DeviceToHost = 1,
    DeviceToDevice = 2,
};

struct MemcpyDesc {
    uint64_t dstAddr = 0;
    uint64_t srcAddr = 0;
    std::size_t size = 0;
    MemcpyKind kind = MemcpyKind::DeviceToDevice;
    bool operator==(const MemcpyDesc& o) const {
        return dstAddr == o.dstAddr && srcAddr == o.srcAddr &&
               size == o.size && kind == o.kind;
    }
};

struct Graph;

struct ConditionalDesc {
    CondKind kind = CondKind::If;
    // Runtime device-side flag address (simulated). A host-side predicate can
    // also be supplied for deterministic tests.
    uint64_t flagAddr = 0;
    // 0 means "use the executor's global iteration ceiling".
    uint32_t maxIterations = 0;
    std::shared_ptr<Graph> body;
    // Optional host-side predicate; takes precedence over flagAddr when set.
    std::function<bool()> predicate;
};

struct Node {
    NodeId id = kInvalidNode;
    NodeType type = NodeType::Kernel;
    StreamId stream = 0;
    KernelDesc kernel;                       // NodeType::Kernel
    MemcpyDesc memcpy;                       // NodeType::Memcpy
    EventId event = 0;                       // EventRecord / EventWait
    ConditionalDesc cond;                    // NodeType::Conditional
    // Execution-only hook; intentionally excluded from topology / parameter
    // comparison so GraphExecUpdate remains a pure structural operation.
    std::function<void()> work;

    bool IsBarrier() const noexcept { return type == NodeType::Conditional; }
};

struct Graph {
    std::vector<Node> nodes;
    // Edge lists are kept sorted and duplicate-free.
    std::vector<std::vector<NodeId>> preds;
    std::vector<std::vector<NodeId>> succs;

    NodeId AddNode(Node n) {
        n.id = static_cast<NodeId>(nodes.size());
        nodes.push_back(std::move(n));
        preds.emplace_back();
        succs.emplace_back();
        return n.id;
    }

    bool HasEdge(NodeId from, NodeId to) const;
    // Returns true when the edge was newly inserted (false if it already
    // existed). No structural mutation on duplicates.
    bool AddEdge(NodeId from, NodeId to);
    std::size_t EdgeCount() const noexcept;
};

std::shared_ptr<Graph> CloneGraph(const Graph& src);

}  // namespace cgl

#endif  // CGL_TYPES_H
