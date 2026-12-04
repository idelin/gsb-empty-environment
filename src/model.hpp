#pragma once

#include "gsb/java_serialization.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace gsb::jser::detail {

enum class NodeKind {
    ClassDescriptor,
    ProxyDescriptor,
    Object,
    Array,
    String,
    ClassValue,
    Enum,
};

enum class EdgeKind {
    Data,
    Super,
    ClassReference,
    Annotation,
};

enum class ReferenceContext {
    ClassDescriptor,
    FieldTypeName,
    Value,
};

enum class ReferenceResolution {
    Resolved,
    OutOfRange,
    Forward,
};

struct FieldDescriptor {
    char type_code = 0;
    std::string name;
    std::string class_name;
    std::size_t name_offset = 0;
    std::size_t type_offset = 0;
};

struct GraphNode {
    std::uint64_t id = 0;
    NodeKind kind = NodeKind::Object;
    std::uint32_t handle = 0;
    std::uint32_t generation = 0;
    std::size_t offset = 0;
    std::string name;
    std::uint64_t serial_uid = 0;
    bool has_serial_uid = false;
    std::uint8_t flags = 0;
    bool has_flags = false;
    std::vector<FieldDescriptor> fields;
    std::vector<std::string> interfaces;
    std::uint64_t array_length = 0;
    char array_component = 0;
    std::uint64_t class_desc_id = 0;
    std::uint64_t super_id = 0;
};

struct GraphEdge {
    std::uint64_t source = 0;
    std::uint64_t target = 0;
    std::size_t offset = 0;
    EdgeKind kind = EdgeKind::Data;
    std::string field;
    std::uint32_t wire_handle = 0;
};

struct HandleRecord {
    std::uint32_t handle = 0;
    std::uint32_t generation = 0;
    std::uint64_t node_id = 0;
    NodeKind kind = NodeKind::Object;
    std::size_t offset = 0;
};

struct ReferenceRecord {
    std::size_t offset = 0;
    std::size_t handle_offset = 0;
    std::uint32_t handle = 0;
    std::uint32_t generation = 0;
    std::uint64_t target_node = 0;
    NodeKind actual_kind = NodeKind::Object;
    ReferenceContext context = ReferenceContext::Value;
    ReferenceResolution resolution = ReferenceResolution::Resolved;
    bool type_mismatch = false;
};

struct ResetEvent {
    std::size_t offset = 0;
    std::uint32_t generation_after = 0;
    std::uint32_t handles_before_reset = 0;
};

struct BlockChunk {
    std::size_t offset = 0;
    std::uint64_t length = 0;
    bool long_form = false;
};

struct StreamModel {
    std::uint16_t magic = 0;
    std::uint16_t version = 0;
    std::vector<GraphNode> nodes;
    std::vector<GraphEdge> edges;
    std::vector<HandleRecord> handles;
    std::unordered_map<std::uint32_t, std::uint64_t> active_handles;
    std::vector<ReferenceRecord> references;
    std::vector<ResetEvent> resets;
    std::vector<BlockChunk> blocks;
    std::vector<Finding> issues;

    bool parse_completed = true;
    bool reader_error_reported = false;
    std::size_t reader_error_offset = 0;
    std::uint64_t max_depth = 0;
    std::uint64_t top_level_items = 0;
    std::uint64_t exception_markers = 0;
};

struct DagMetrics {
    std::uint64_t distinct_reachable_nodes = 0;
    std::uint64_t unfolded_occurrences = 0;
    std::uint64_t max_path_depth = 0;
    double amplification_ratio = 0.0;
    std::uint64_t hotspot_node = 0;
    std::uint64_t hotspot_occurrences = 0;
};

} // namespace gsb::jser::detail
