#include "detectors.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <future>
#include <optional>
#include <unordered_map>

namespace gsb::jser::detail {

namespace {

Finding make_finding(std::size_t offset, FindingCode code, FindingSeverity severity,
                     std::string message, std::string detail = {}) {
    Finding finding;
    finding.offset = offset;
    finding.code = code;
    finding.severity = severity;
    finding.code_name = finding_code_name(code);
    finding.message = std::move(message);
    finding.detail = std::move(detail);
    return finding;
}

std::string normalize_name(std::string value) {
    for (char& character : value) {
        if (character == '/') character = '.';
    }
    while (!value.empty() && value.front() == '[') {
        value.erase(value.begin());
    }
    if (value.size() >= 2 && value.front() == 'L' && value.back() == ';') {
        value = value.substr(1, value.size() - 2);
    }
    return value;
}

bool glob_match(const std::string& text, const std::string& pattern) {
    std::size_t text_index = 0;
    std::size_t pattern_index = 0;
    std::size_t star_position = std::string::npos;
    std::size_t match_position = 0;

    while (text_index < text.size()) {
        if (pattern_index < pattern.size() &&
            (pattern[pattern_index] == '?' || pattern[pattern_index] == text[text_index])) {
            ++text_index;
            ++pattern_index;
        } else if (pattern_index < pattern.size() && pattern[pattern_index] == '*') {
            star_position = ++pattern_index;
            match_position = text_index;
        } else if (star_position != std::string::npos) {
            pattern_index = star_position + 1;
            ++match_position;
            text_index = match_position;
        } else {
            return false;
        }
    }
    while (pattern_index < pattern.size() && pattern[pattern_index] == '*') {
        ++pattern_index;
    }
    return pattern_index == pattern.size();
}

bool pattern_matches(const std::string& class_name, const std::string& pattern) {
    if (pattern.empty()) return false;
    const std::string normalized = normalize_name(class_name);
    const std::string normalized_pattern = normalize_name(pattern);
    if (normalized_pattern.find('*') != std::string::npos ||
        normalized_pattern.find('?') != std::string::npos) {
        return glob_match(normalized, normalized_pattern);
    }
    return normalized == normalized_pattern;
}

bool any_pattern_matches(const std::string& class_name,
                         const std::vector<std::string>& patterns) {
    return std::any_of(patterns.begin(), patterns.end(),
                       [&](const std::string& pattern) {
                           return pattern_matches(class_name, pattern);
                       });
}

bool prefix_allowed(const std::string& class_name,
                    const std::vector<std::string>& prefixes) {
    const std::string normalized = normalize_name(class_name);
    return std::any_of(prefixes.begin(), prefixes.end(),
                       [&](const std::string& prefix) {
                           const std::string normalized_prefix = normalize_name(prefix);
                           return normalized.rfind(normalized_prefix, 0) == 0;
                       });
}

bool uid_matches(std::uint64_t serial_uid, const std::vector<std::string>& tokens) {
    for (const std::string& token : tokens) {
        if (token.empty()) continue;
        try {
            if (token.rfind("0x", 0) == 0 || token.rfind("0X", 0) == 0) {
                if (std::stoull(token, nullptr, 16) == serial_uid) return true;
            } else if (token[0] == '-') {
                const long long value = std::stoll(token);
                if (static_cast<std::uint64_t>(static_cast<std::int64_t>(value)) == serial_uid) {
                    return true;
                }
            } else {
                const std::uint64_t unsigned_value = std::stoull(token);
                if (unsigned_value == serial_uid) return true;
                const long long signed_value = std::stoll(token);
                if (static_cast<std::uint64_t>(static_cast<std::int64_t>(signed_value)) ==
                    serial_uid) {
                    return true;
                }
            }
        } catch (...) {
            // Invalid configuration tokens are ignored; valid UID checks remain available.
        }
    }
    return false;
}

const char* node_kind_name(NodeKind kind) {
    switch (kind) {
        case NodeKind::ClassDescriptor: return "TC_CLASSDESC";
        case NodeKind::ProxyDescriptor: return "TC_PROXYCLASSDESC";
        case NodeKind::Object: return "TC_OBJECT";
        case NodeKind::Array: return "TC_ARRAY";
        case NodeKind::String: return "TC_STRING/TC_LONGSTRING";
        case NodeKind::ClassValue: return "TC_CLASS";
        case NodeKind::Enum: return "TC_ENUM";
    }
    return "unknown";
}

const char* reference_context_name(ReferenceContext context) {
    switch (context) {
        case ReferenceContext::ClassDescriptor: return "classDesc";
        case ReferenceContext::FieldTypeName: return "fieldTypeName";
        case ReferenceContext::Value: return "value";
    }
    return "value";
}

std::string node_label(const StreamModel& model, std::uint64_t node_id) {
    if (node_id == 0 || node_id > model.nodes.size()) return "<unresolved>";
    const GraphNode& node = model.nodes[static_cast<std::size_t>(node_id - 1)];
    std::string label = node_kind_name(node.kind);
    if (!node.name.empty()) {
        label += " ";
        label += node.name;
    }
    if (node.handle != 0) {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), " handle=0x%08X",
                      static_cast<unsigned>(node.handle));
        label += buffer;
    }
    return label;
}

struct AdjacentEdge {
    std::uint64_t target;
    std::size_t offset;
    std::string field;
};

void collect_cycles(const StreamModel& model, EdgeKind edge_kind, FindingCode code,
                    const AuditConfig& config, std::vector<Finding>& findings) {
    const std::size_t node_count = model.nodes.size();
    std::vector<std::vector<AdjacentEdge>> adjacency(node_count + 1);
    for (const GraphEdge& edge : model.edges) {
        if (edge.kind != edge_kind || edge.source == 0 || edge.target == 0 ||
            edge.source > node_count || edge.target > node_count) {
            continue;
        }
        adjacency[static_cast<std::size_t>(edge.source)].push_back(
            {edge.target, edge.offset, edge.field});
    }

    std::vector<int> color(node_count + 1, 0);
    std::vector<std::size_t> next_edge(node_count + 1, 0);
    std::vector<std::uint64_t> stack;

    for (std::uint64_t root = 1; root <= node_count; ++root) {
        if (color[static_cast<std::size_t>(root)] != 0 || findings.size() >= config.max_cycle_findings) {
            continue;
        }
        color[static_cast<std::size_t>(root)] = 1;
        stack.push_back(root);

        while (!stack.empty() && findings.size() < config.max_cycle_findings) {
            const std::uint64_t current = stack.back();
            const std::size_t index = static_cast<std::size_t>(current);
            if (next_edge[index] < adjacency[index].size()) {
                const AdjacentEdge& edge = adjacency[index][next_edge[index]++];
                const std::size_t target_index = static_cast<std::size_t>(edge.target);
                if (color[target_index] == 0) {
                    color[target_index] = 1;
                    stack.push_back(edge.target);
                } else if (color[target_index] == 1) {
                    const auto cycle_start =
                        std::find(stack.begin(), stack.end(), edge.target);
                    std::string path;
                    if (cycle_start != stack.end()) {
                        for (auto it = cycle_start; it != stack.end(); ++it) {
                            if (!path.empty()) path += " -> ";
                            path += node_label(model, *it);
                        }
                        path += " -> ";
                        path += node_label(model, edge.target);
                    }
                    findings.push_back(make_finding(
                        edge.offset, code, FindingSeverity::Critical,
                        edge_kind == EdgeKind::Super
                            ? "Cyclic superClassDesc chain detected"
                            : "Cyclic object/reference graph detected",
                        std::string("A bounded static traversal encountered a back edge; "
                                    "recursive expansion or naive deserialization can exhaust "
                                    "the call stack. Cycle path: ") +
                            path));
                }
            } else {
                color[index] = 2;
                stack.pop_back();
            }
        }
    }
}

std::uint64_t saturated_add(std::uint64_t left, std::uint64_t right, std::uint64_t cap) {
    if (left >= cap || right >= cap || left > cap - right) return cap;
    return left + right;
}

} // namespace

std::vector<Finding> detect_class_security(const StreamModel& model, const AuditConfig& config) {
    std::vector<Finding> findings;
    if (!config.enable_class_detection) return findings;

    for (const GraphNode& node : model.nodes) {
        const bool descriptor = node.kind == NodeKind::ClassDescriptor ||
                                node.kind == NodeKind::ProxyDescriptor;
        if (!descriptor) continue;

        const std::string class_name = normalize_name(node.name);

        if (node.kind == NodeKind::ClassDescriptor) {
            if (any_pattern_matches(node.name, config.gadget_class_names)) {
                findings.push_back(make_finding(
                    node.offset, FindingCode::GadgetClassName, FindingSeverity::Critical,
                    "Class name matches configurable Java gadget blacklist",
                    "class=" + node.name));
            }
            if (node.has_serial_uid && uid_matches(node.serial_uid, config.gadget_serial_uids)) {
                char uid_buffer[32];
                std::snprintf(uid_buffer, sizeof(uid_buffer), "0x%016llX",
                              static_cast<unsigned long long>(node.serial_uid));
                findings.push_back(make_finding(
                    node.offset, FindingCode::GadgetSerialUid, FindingSeverity::Critical,
                    "serialVersionUID matches configurable gadget blacklist",
                    "class=" + node.name + " serialVersionUID=" + uid_buffer));
            }
            if (config.enforce_whitelist &&
                !prefix_allowed(node.name, config.allowed_class_prefixes)) {
                findings.push_back(make_finding(
                    node.offset, FindingCode::ClassNotWhitelisted, FindingSeverity::Critical,
                    "Class descriptor is outside the configured allowed package prefixes",
                    "class=" + node.name));
            }
        }

        for (const std::string& interface_name : node.interfaces) {
            if (any_pattern_matches(interface_name, config.gadget_proxy_interfaces)) {
                findings.push_back(make_finding(
                    node.offset, FindingCode::GadgetProxyInterface, FindingSeverity::Critical,
                    "Dynamic proxy interface matches configurable gadget blacklist",
                    "interface=" + interface_name));
            }
            if (config.enforce_whitelist &&
                !prefix_allowed(interface_name, config.allowed_class_prefixes)) {
                findings.push_back(make_finding(
                    node.offset, FindingCode::ClassNotWhitelisted, FindingSeverity::Critical,
                    "Proxy interface is outside the configured allowed package prefixes",
                    "interface=" + interface_name));
            }
        }

        for (const FieldDescriptor& field : node.fields) {
            if (!field.class_name.empty() &&
                any_pattern_matches(field.class_name, config.gadget_class_names)) {
                findings.push_back(make_finding(
                    field.type_offset != 0 ? field.type_offset : node.offset,
                    FindingCode::GadgetClassName, FindingSeverity::Critical,
                    "Field type signature matches configurable gadget blacklist",
                    "class=" + node.name + " field=" + field.name +
                        " type=" + field.class_name));
            }
        }

        if (node.has_flags) {
            const std::uint8_t flags = node.flags;
            char flags_buffer[8];
            std::snprintf(flags_buffer, sizeof(flags_buffer), "0x%02X",
                         static_cast<unsigned>(flags));

            if ((flags & SC_SERIALIZABLE) != 0 && (flags & SC_EXTERNALIZABLE) != 0) {
                findings.push_back(make_finding(
                    node.offset, FindingCode::FlagsConflict, FindingSeverity::Critical,
                    "SC_SERIALIZABLE and SC_EXTERNALIZABLE are simultaneously set",
                    "class=" + node.name + " flags=" + flags_buffer));
            }
            if ((flags & SC_ENUM) != 0 && (flags & SC_EXTERNALIZABLE) != 0) {
                findings.push_back(make_finding(
                    node.offset, FindingCode::FlagsConflict, FindingSeverity::Critical,
                    "SC_ENUM and SC_EXTERNALIZABLE are simultaneously set",
                    "class=" + node.name + " flags=" + flags_buffer));
            }
            if ((flags & SC_ENUM) != 0 && !node.fields.empty()) {
                findings.push_back(make_finding(
                    node.offset, FindingCode::EnumFieldsPresent, FindingSeverity::Critical,
                    "SC_ENUM class descriptor declares non-zero serialized fields",
                    "class=" + node.name + " field_count=" +
                        std::to_string(node.fields.size())));
            }
            const std::uint8_t known_flags =
                SC_WRITE_METHOD | SC_SERIALIZABLE | SC_EXTERNALIZABLE | SC_BLOCK_DATA | SC_ENUM;
            if ((flags & static_cast<std::uint8_t>(~known_flags)) != 0) {
                findings.push_back(make_finding(
                    node.offset, FindingCode::UnknownClassFlags, FindingSeverity::Warning,
                    "Class descriptor contains unknown protocol flag bits",
                    "class=" + node.name + " flags=" + flags_buffer));
            }
        }

        std::unordered_map<std::string, std::size_t> first_field_offset;
        for (const FieldDescriptor& field : node.fields) {
            auto insertion = first_field_offset.emplace(field.name, field.name_offset);
            if (!insertion.second) {
                findings.push_back(make_finding(
                    field.name_offset != 0 ? field.name_offset : node.offset,
                    FindingCode::DuplicateFieldName, FindingSeverity::Warning,
                    "Duplicate field name within one class descriptor",
                    "class=" + node.name + " field=" + field.name));
            }
        }
    }

    return findings;
}

std::vector<Finding> detect_handle_integrity(const StreamModel& model,
                                             const AuditConfig& config) {
    std::vector<Finding> findings;
    if (!config.enable_handle_detection) return findings;

    for (const ReferenceRecord& reference : model.references) {
        char handle_buffer[16];
        std::snprintf(handle_buffer, sizeof(handle_buffer), "0x%08X",
                      static_cast<unsigned>(reference.handle));
        if (reference.resolution == ReferenceResolution::OutOfRange) {
            findings.push_back(make_finding(
                reference.offset, FindingCode::ReferenceOutOfRange, FindingSeverity::Critical,
                "TC_REFERENCE handle is below the Java wire handle base",
                "handle=" + std::string(handle_buffer) +
                    " base=0x007E0000 context=" + reference_context_name(reference.context)));
        } else if (reference.resolution == ReferenceResolution::Forward) {
            findings.push_back(make_finding(
                reference.offset, FindingCode::ForwardReference, FindingSeverity::Critical,
                "TC_REFERENCE points to a handle that has not been assigned yet",
                "handle=" + std::string(handle_buffer) +
                    " context=" + reference_context_name(reference.context)));
        } else if (reference.type_mismatch) {
            findings.push_back(make_finding(
                reference.offset, FindingCode::HandleTypeMismatch, FindingSeverity::Critical,
                "TC_REFERENCE resolves to an incompatible handle kind",
                "handle=" + std::string(handle_buffer) + " actual=" +
                    node_kind_name(reference.actual_kind) + " expected_context=" +
                    reference_context_name(reference.context)));
        }
    }

    collect_cycles(model, EdgeKind::Data, FindingCode::ObjectCycle, config, findings);
    collect_cycles(model, EdgeKind::Super, FindingCode::ClassCycle, config, findings);
    return findings;
}

DagMetrics analyze_dag(const StreamModel& model, const AuditConfig& config) {
    DagMetrics metrics;
    const std::size_t node_count = model.nodes.size();
    std::vector<std::vector<std::uint64_t>> adjacency(node_count + 1);
    std::vector<std::uint64_t> indegree(node_count + 1, 0);

    for (const GraphEdge& edge : model.edges) {
        if (edge.kind != EdgeKind::Data || edge.target == 0 || edge.target > node_count ||
            edge.source > node_count) {
            continue;
        }
        adjacency[static_cast<std::size_t>(edge.source)].push_back(edge.target);
        ++indegree[static_cast<std::size_t>(edge.target)];
    }

    std::vector<std::uint64_t> queue;
    queue.reserve(node_count + 1);
    for (std::uint64_t node = 0; node <= node_count; ++node) {
        if (indegree[static_cast<std::size_t>(node)] == 0) queue.push_back(node);
    }

    std::vector<std::uint64_t> topological;
    topological.reserve(node_count + 1);
    for (std::size_t head = 0; head < queue.size(); ++head) {
        const std::uint64_t current = queue[head];
        topological.push_back(current);
        for (std::uint64_t target : adjacency[static_cast<std::size_t>(current)]) {
            if (--indegree[static_cast<std::size_t>(target)] == 0) {
                queue.push_back(target);
            }
        }
    }

    const std::uint64_t cap = config.max_dag_unfolded_occurrences;
    std::vector<std::uint64_t> expanded(node_count + 1, 1);
    std::vector<std::uint64_t> path_depth(node_count + 1, 0);
    expanded[0] = 0;

    for (auto it = topological.rbegin(); it != topological.rend(); ++it) {
        const std::uint64_t current = *it;
        if (current != 0) expanded[current] = 1;
        std::uint64_t total = current == 0 ? 0 : 1;
        for (std::uint64_t target : adjacency[static_cast<std::size_t>(current)]) {
            total = saturated_add(total, expanded[static_cast<std::size_t>(target)], cap);
        }
        expanded[static_cast<std::size_t>(current)] = total;
    }

    for (std::uint64_t current : topological) {
        for (std::uint64_t target : adjacency[static_cast<std::size_t>(current)]) {
            path_depth[static_cast<std::size_t>(target)] =
                std::max(path_depth[static_cast<std::size_t>(target)],
                        path_depth[static_cast<std::size_t>(current)] + 1);
            metrics.max_path_depth = std::max(metrics.max_path_depth,
                                              path_depth[static_cast<std::size_t>(target)]);
        }
    }

    std::vector<char> reachable(node_count + 1, false);
    std::vector<std::uint64_t> bfs;
    for (std::uint64_t target : adjacency[0]) {
        if (!reachable[static_cast<std::size_t>(target)]) {
            reachable[static_cast<std::size_t>(target)] = true;
            bfs.push_back(target);
        }
    }
    for (std::size_t head = 0; head < bfs.size(); ++head) {
        const std::uint64_t current = bfs[head];
        ++metrics.distinct_reachable_nodes;
        for (std::uint64_t target : adjacency[static_cast<std::size_t>(current)]) {
            if (!reachable[static_cast<std::size_t>(target)]) {
                reachable[static_cast<std::size_t>(target)] = true;
                bfs.push_back(target);
            }
        }
    }

    metrics.unfolded_occurrences = expanded[0];
    metrics.amplification_ratio =
        static_cast<double>(metrics.unfolded_occurrences) /
        static_cast<double>(std::max<std::uint64_t>(1, metrics.distinct_reachable_nodes));

    for (std::uint64_t node = 1; node <= node_count; ++node) {
        if (expanded[node] > metrics.hotspot_occurrences) {
            metrics.hotspot_occurrences = expanded[node];
            metrics.hotspot_node = node;
        }
    }
    return metrics;
}

std::vector<Finding> detect_resource_amplification(const StreamModel& model,
                                                   const AuditConfig& config) {
    std::vector<Finding> findings;
    if (!config.enable_resource_detection) return findings;

    for (const GraphNode& node : model.nodes) {
        if (node.kind == NodeKind::Array && node.array_length > config.max_array_length) {
            findings.push_back(make_finding(
                node.offset, FindingCode::ArrayLengthRedline, FindingSeverity::Critical,
                "TC_ARRAY length exceeds configured red line",
                "length=" + std::to_string(node.array_length) +
                    " limit=" + std::to_string(config.max_array_length) +
                    " component=" + (node.array_component ? std::string(1, node.array_component)
                                                          : std::string("unknown"))));
        }
    }

    const DagMetrics metrics = analyze_dag(model, config);
    const bool occurrence_exceeded =
        metrics.unfolded_occurrences >= config.max_dag_unfolded_occurrences;
    const bool ratio_exceeded =
        metrics.amplification_ratio > config.max_dag_amplification_ratio;
    if (occurrence_exceeded || ratio_exceeded) {
        const GraphNode* hotspot =
            metrics.hotspot_node != 0 && metrics.hotspot_node <= model.nodes.size()
                ? &model.nodes[static_cast<std::size_t>(metrics.hotspot_node - 1)]
                : nullptr;
        findings.push_back(make_finding(
            hotspot != nullptr ? hotspot->offset : 0, FindingCode::DagAmplification,
            FindingSeverity::Critical,
            "Shared-handle DAG exhibits bounded exponential expansion",
            "distinct_nodes=" + std::to_string(metrics.distinct_reachable_nodes) +
                " unfolded_occurrences=" + std::to_string(metrics.unfolded_occurrences) +
                " ratio=" + std::to_string(metrics.amplification_ratio) +
                " max_path_depth=" + std::to_string(metrics.max_path_depth) +
                " occurrence_limit=" +
                std::to_string(config.max_dag_unfolded_occurrences)));
    }

    return findings;
}

std::vector<Finding> detect_reset_smuggling(const StreamModel& model,
                                            const AuditConfig& config) {
    std::vector<Finding> findings;
    if (!config.enable_reset_detection || config.reset_policy == ResetPolicy::Ignore) {
        return findings;
    }

    for (const ResetEvent& reset : model.resets) {
        if (config.reset_policy == ResetPolicy::Strict) {
            findings.push_back(make_finding(
                reset.offset, FindingCode::ResetPolicyBlocked, FindingSeverity::Critical,
                "TC_RESET is blocked by strict stream policy",
                "reset_generation=" + std::to_string(reset.generation_after) +
                    " handles_cleared=" + std::to_string(reset.handles_before_reset)));
        } else {
            findings.push_back(make_finding(
                reset.offset, FindingCode::ResetDetected, FindingSeverity::Warning,
                "TC_RESET clears the wire handle table",
                "reset_generation=" + std::to_string(reset.generation_after) +
                    " handles_cleared=" + std::to_string(reset.handles_before_reset)));
        }
    }

    std::uint32_t reuse_findings = 0;
    for (const ReferenceRecord& reference : model.references) {
        if (reference.generation == 0 || reuse_findings >= config.max_cycle_findings) continue;
        for (const HandleRecord& historical : model.handles) {
            if (historical.handle == reference.handle &&
                historical.generation < reference.generation) {
                char handle_buffer[16];
                std::snprintf(handle_buffer, sizeof(handle_buffer), "0x%08X",
                              static_cast<unsigned>(reference.handle));
                findings.push_back(make_finding(
                    reference.offset, FindingCode::ResetHandleReuse, FindingSeverity::Warning,
                    "Reference reuses a wire handle number from before TC_RESET",
                    std::string("handle=") + handle_buffer +
                        " reference_generation=" + std::to_string(reference.generation)));
                ++reuse_findings;
                break;
            }
        }
    }

    return findings;
}

std::vector<Finding> run_detectors_parallel(const StreamModel& model,
                                            const AuditConfig& config) {
    std::vector<Finding> findings;

    if (!config.parallel_detectors) {
        auto append = [&](std::vector<Finding> part) {
            findings.insert(findings.end(), part.begin(), part.end());
        };
        if (config.enable_class_detection) append(detect_class_security(model, config));
        if (config.enable_handle_detection) append(detect_handle_integrity(model, config));
        if (config.enable_resource_detection) append(detect_resource_amplification(model, config));
        if (config.enable_reset_detection) append(detect_reset_smuggling(model, config));
        return findings;
    }

    std::vector<std::future<std::vector<Finding>>> futures;
    if (config.enable_class_detection) {
        futures.push_back(std::async(std::launch::async, [&] {
            return detect_class_security(model, config);
        }));
    }
    if (config.enable_handle_detection) {
        futures.push_back(std::async(std::launch::async, [&] {
            return detect_handle_integrity(model, config);
        }));
    }
    if (config.enable_resource_detection) {
        futures.push_back(std::async(std::launch::async, [&] {
            return detect_resource_amplification(model, config);
        }));
    }
    if (config.enable_reset_detection) {
        futures.push_back(std::async(std::launch::async, [&] {
            return detect_reset_smuggling(model, config);
        }));
    }

    for (auto& future : futures) {
        std::vector<Finding> part = future.get();
        findings.insert(findings.end(), part.begin(), part.end());
    }
    return findings;
}

} // namespace gsb::jser::detail
