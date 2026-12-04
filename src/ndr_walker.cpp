#include "rpc_audit_internal.hpp"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <set>
#include <sstream>

namespace gsb::rpc::internal {

namespace {

struct ReferentNode {
    std::uint64_t id = 0;
    const Type* type = nullptr;
    std::string signature;
    std::string type_name;
    std::uint64_t slot_offset = 0;
};

struct GraphEdge {
    std::uint64_t from = 0;  // 0 == root inline region
    std::uint64_t to = 0;
    std::uint64_t offset = 0;
    std::string path;
    std::string pointer_type;
};

struct ReferentTask {
    std::uint64_t id = 0;
    const Type* type = nullptr;
    std::string path;
};

class NdrWalker {
public:
    NdrWalker(const Type* root, NdrSyntax syntax, const std::uint8_t* data,
              std::size_t len, const AuditPolicy& policy, std::string root_path,
              bool little_endian, const IHandleResolver* resolver,
              std::vector<Alert>& alerts)
        : root_(root), syntax_(syntax), data_(data), len_(len), policy_(policy),
          root_path_(std::move(root_path)), little_(little_endian),
          resolver_(resolver), alerts_(alerts) {}

    std::size_t pos() const { return pos_; }

    void run() {
        if (root_ == nullptr) {
            add(AlertCode::SchemaDepthExceeded, "null root schema type", 0);
            return;
        }
        walk_inline(root_, root_path_, 0);

        // Deferred referents are emitted after the inline region, in the order
        // their pointer slots were encountered.
        while (!tasks_.empty() && !fatal_ && !budget_stop_) {
            ReferentTask task = tasks_.front();
            tasks_.pop_front();
            auto it = refs_.find(task.id);
            if (it == refs_.end()) continue;
            current_ref_ = task.id;
            walk_inline(task.type, task.path, 0);
            current_ref_ = 0;
        }

        if (policy_.check_trailing_bytes && !fatal_ && pos_ < len_) {
            add(AlertCode::TrailingBytes,
                "schema consumed " + std::to_string(pos_) + " of " +
                    std::to_string(len_) + " bytes; " +
                    std::to_string(len_ - pos_) + " trailing byte(s)",
                pos_, root_->name, root_path_);
        }

        analyze_referent_graph();
    }

private:
    std::uint32_t slot_width() const { return syntax_ == NdrSyntax::Ndr64 ? 8u : 4u; }

    void add(AlertCode code, std::string message, std::uint64_t offset,
             std::string type = {}, std::string path = {}) {
        if (type.empty()) type = root_ ? root_->name : "";
        if (path.empty()) path = root_path_;
        add_alert(alerts_, code, std::move(message), offset, std::move(type),
                  std::move(path));
    }

    bool can_read(std::size_t count) const {
        return static_cast<std::uint64_t>(pos_) + count <= len_;
    }

    std::uint64_t read_raw(std::uint32_t width) {
        std::uint64_t value = 0;
        if (little_) {
            for (std::uint32_t i = 0; i < width; ++i) {
                value |= static_cast<std::uint64_t>(data_[pos_ + i]) << (8 * i);
            }
        } else {
            for (std::uint32_t i = 0; i < width; ++i) {
                value = (value << 8) | data_[pos_ + i];
            }
        }
        pos_ += width;
        return value;
    }

    // Align the reader to `alignment` (power of two) and, in strict mode,
    // verify the inserted padding octets are zero.
    bool align_to(std::uint32_t alignment, const std::string& path) {
        if (alignment <= 1) return true;
        std::uint64_t current = pos_;
        std::uint32_t pad =
            static_cast<std::uint32_t>((alignment - (current % alignment)) % alignment);
        if (pad == 0) return true;
        if (current + pad > len_) {
            add(AlertCode::BufferOverrun,
                "alignment padding of " + std::to_string(pad) +
                    " byte(s) at offset " + std::to_string(current) +
                    " exceeds buffer length " + std::to_string(len_),
                current, "", path);
            pos_ = len_;
            fatal_ = true;
            return false;
        }
        if (policy_.strict_padding_zero) {
            for (std::uint32_t i = 0; i < pad; ++i) {
                if (data_[current + i] != 0) {
                    char hex[8];
                    std::snprintf(hex, sizeof(hex), "%02x", data_[current + i]);
                    add(AlertCode::AlignmentPaddingNonZero,
                        "non-zero alignment padding 0x" + std::string(hex) +
                            " at offset " + std::to_string(current + i) +
                            " (expected 0x00)",
                        current + i, "", path);
                    break;
                }
            }
        }
        pos_ += pad;
        return true;
    }

    std::uint64_t read_count_field(const std::string& path) {
        std::uint32_t width = slot_width();
        if (!align_to(width, path)) return 0;
        if (!can_read(width)) {
            add(AlertCode::BufferOverrun,
                "cannot read " + std::to_string(width) + "-byte count field at offset " +
                    std::to_string(pos_),
                pos_, "", path);
            fatal_ = true;
            return 0;
        }
        return read_raw(width);
    }

    void walk_inline(const Type* type, const std::string& path, std::uint32_t depth) {
        if (fatal_ || budget_stop_) return;
        if (type == nullptr) {
            add(AlertCode::SchemaDepthExceeded, "missing schema type at " + path,
                pos_, "", path);
            fatal_ = true;
            return;
        }
        if (depth > policy_.max_schema_depth) {
            add(AlertCode::SchemaDepthExceeded,
                "schema nesting depth exceeds budget " +
                    std::to_string(policy_.max_schema_depth) + " at " + path,
                pos_, type->name, path);
            fatal_ = true;
            return;
        }

        switch (type->kind) {
            case TypeKind::Bool:
            case TypeKind::Int8:
            case TypeKind::UInt8:
            case TypeKind::Int16:
            case TypeKind::UInt16:
            case TypeKind::WChar:
            case TypeKind::Int32:
            case TypeKind::UInt32:
            case TypeKind::Int64:
            case TypeKind::UInt64:
            case TypeKind::Float32:
            case TypeKind::Float64:
            case TypeKind::Enum:
                walk_scalar(type, path);
                return;
            case TypeKind::String:
                walk_string(type, path);
                return;
            case TypeKind::Struct:
                walk_struct(type, path, depth);
                return;
            case TypeKind::Array:
                walk_array(type, path, depth);
                return;
            case TypeKind::Union:
                walk_union(type, path);
                return;
            case TypeKind::UniquePointer:
            case TypeKind::FullPointer:
                walk_pointer(type, path);
                return;
            case TypeKind::ContextHandle:
                walk_context_handle(type, path);
                return;
        }
    }

    void walk_scalar(const Type* type, const std::string& path) {
        std::uint32_t alignment = type_alignment(type, syntax_);
        if (!align_to(alignment, path)) return;
        std::uint64_t offset = pos_;
        std::uint32_t width = type->wire_size;
        if (!can_read(width)) {
            add(AlertCode::BufferOverrun,
                "scalar '" + type->name + "' needs " + std::to_string(width) +
                    " byte(s) at offset " + std::to_string(offset) +
                    " but buffer has " + std::to_string(len_ - offset) + " remaining",
                offset, type->name, path);
            pos_ = len_;
            fatal_ = true;
            return;
        }
        std::uint64_t value = read_raw(width);
        if (type->kind == TypeKind::Enum && !type->enum_values.empty()) {
            std::int64_t signed_value = 0;
            switch (width) {
                case 1: signed_value = static_cast<std::int8_t>(value); break;
                case 2: signed_value = static_cast<std::int16_t>(value); break;
                case 4: signed_value = static_cast<std::int32_t>(value); break;
                default: signed_value = static_cast<std::int64_t>(value); break;
            }
            bool allowed = false;
            for (std::int64_t candidate : type->enum_values) {
                if (candidate == signed_value) { allowed = true; break; }
            }
            if (!allowed) {
                add(AlertCode::InvalidEnumValue,
                    "enum '" + type->name + "' carries illegal value " +
                        std::to_string(signed_value),
                    offset, type->name, path);
            }
        }
    }

    void walk_string(const Type* type, const std::string& path) {
        std::uint64_t count = read_count_field(path + ".MaxCount");
        if (fatal_) return;
        if (count > policy_.max_array_elements) {
            add(AlertCode::ArrayCountTooLarge,
                "string code-unit count " + std::to_string(count) +
                    " exceeds element budget " + std::to_string(policy_.max_array_elements),
                pos_, type->name, path);
            fatal_ = true;
            return;
        }
        std::uint32_t unit = type->wide_string ? 2u : 1u;
        std::uint64_t units_bytes = 0;
        if (__builtin_mul_overflow(count, static_cast<std::uint64_t>(unit), &units_bytes)) {
            add(AlertCode::CountSizeWrap,
                "string count " + std::to_string(count) + " * unit " +
                    std::to_string(unit) + " wraps 64-bit size",
                pos_, type->name, path);
            fatal_ = true;
            return;
        }
        if (!can_read(static_cast<std::size_t>(units_bytes))) {
            add(AlertCode::BufferOverrun,
                "string '" + type->name + "' needs " + std::to_string(units_bytes) +
                    " code-unit byte(s) at offset " + std::to_string(pos_) +
                    " but only " + std::to_string(len_ - pos_) + " remain",
                pos_, type->name, path);
            pos_ = len_;
            fatal_ = true;
            return;
        }
        if (count == 0) {
            add(AlertCode::StringMissingTerminator,
                "string '" + type->name + "' has zero code units (no NUL terminator)",
                pos_, type->name, path);
        } else {
            std::uint64_t terminator_offset = pos_ + (count - 1) * unit;
            bool terminated = false;
            if (unit == 1) {
                terminated = data_[terminator_offset] == 0;
            } else {
                std::uint16_t code_unit = static_cast<std::uint16_t>(
                    little_ ? data_[terminator_offset] |
                                  (data_[terminator_offset + 1] << 8)
                            : (data_[terminator_offset] << 8) |
                                  data_[terminator_offset + 1]);
                terminated = code_unit == 0;
            }
            if (!terminated) {
                add(AlertCode::StringMissingTerminator,
                    "string '" + type->name + "' lacks trailing NUL terminator at offset " +
                        std::to_string(terminator_offset),
                    terminator_offset, type->name, path);
            }
        }
        pos_ += static_cast<std::size_t>(units_bytes);
    }

    void walk_struct(const Type* type, const std::string& path, std::uint32_t depth) {
        if (!align_to(type_alignment(type, syntax_), path)) return;
        for (const Field& field : type->fields) {
            if (field.type == nullptr) continue;
            walk_inline(field.type, path + "." + field.name, depth + 1);
            if (fatal_) return;
        }
    }

    // Emit the MaxCount * elem_size wrap check appropriate to the flavor's
    // count width: NDR32 emulates 32-bit stub arithmetic, NDR64 64-bit.
    void check_count_product_wrap(std::uint64_t max_count, const Type* element,
                                   const std::string& path) {
        std::uint64_t stride = 0;
        if (!static_stride(element, syntax_, stride)) return;
        std::uint64_t product = 0;
        bool overflow64 = __builtin_mul_overflow(max_count, stride, &product);
        if (syntax_ == NdrSyntax::Ndr32) {
            if (product > UINT32_MAX || overflow64) {
                std::uint32_t wrapped = static_cast<std::uint32_t>(
                    static_cast<std::uint32_t>(max_count) *
                    static_cast<std::uint32_t>(stride));
                add(AlertCode::CountSizeWrap,
                    "NDR32 size multiplication wraps 32-bit: MaxCount=" +
                        std::to_string(max_count) + " * elem_size=" +
                        std::to_string(stride) + " = " + std::to_string(product) +
                        " -> wrapped " + std::to_string(wrapped) +
                        " (attacker-controlled undersized allocation)",
                    pos_, element->name + "[]", path);
            }
        } else if (overflow64) {
            add(AlertCode::CountSizeWrap,
                "NDR64 size multiplication wraps 64-bit: MaxCount=" +
                    std::to_string(max_count) + " * elem_size=" +
                    std::to_string(stride) + " overflows uint64",
                pos_, element->name + "[]", path);
        }
    }

    void walk_elements(const Type* element, std::uint64_t count,
                       const std::string& path, std::uint32_t depth) {
        for (std::uint64_t i = 0; i < count; ++i) {
            if (i >= policy_.max_array_elements) {
                add(AlertCode::ArrayCountTooLarge,
                    "array element count " + std::to_string(count) +
                        " exceeds walk budget " +
                        std::to_string(policy_.max_array_elements),
                    pos_, element->name + "[]", path);
                fatal_ = true;
                return;
            }
            std::string element_path = path + "[" + std::to_string(i) + "]";
            walk_inline(element, element_path, depth + 1);
            if (fatal_) return;
        }
    }

    void walk_array(const Type* type, const std::string& path, std::uint32_t depth) {
        const Type* element = type->element;
        if (element == nullptr) {
            add(AlertCode::SchemaDepthExceeded, "array has no element type", pos_,
                type->name, path);
            fatal_ = true;
            return;
        }

        switch (type->array_kind) {
            case ArrayKind::Fixed: {
                walk_elements(element, type->fixed_count, path, depth);
                return;
            }
            case ArrayKind::Conformant: {
                std::uint64_t max_count = read_count_field(path + ".MaxCount");
                if (fatal_) return;
                check_count_product_wrap(max_count, element, path + ".MaxCount");
                walk_elements(element, max_count, path, depth);
                return;
            }
            case ArrayKind::Varying: {
                std::uint64_t offset = read_count_field(path + ".Offset");
                if (fatal_) return;
                std::uint64_t actual = read_count_field(path + ".ActualCount");
                if (fatal_) return;
                check_offset_bounds(offset, actual, type->capacity, path, false);
                walk_elements(element, actual, path, depth);
                return;
            }
            case ArrayKind::ConformantVarying: {
                std::uint64_t max_count = read_count_field(path + ".MaxCount");
                if (fatal_) return;
                std::uint64_t offset = read_count_field(path + ".Offset");
                if (fatal_) return;
                std::uint64_t actual = read_count_field(path + ".ActualCount");
                if (fatal_) return;
                check_count_product_wrap(max_count, element, path + ".MaxCount");
                check_offset_bounds(offset, actual, max_count, path, true);
                walk_elements(element, actual, path, depth);
                return;
            }
        }
    }

    void check_offset_bounds(std::uint64_t offset, std::uint64_t actual,
                             std::uint64_t max_count, const std::string& path,
                             bool max_is_wire) {
        std::uint64_t span = 0;
        bool sum_overflow = __builtin_add_overflow(offset, actual, &span);
        if (sum_overflow || span > max_count) {
            add(AlertCode::ArrayBoundsViolation,
                std::string("array bounds violation: Offset=") +
                    std::to_string(offset) + " + ActualCount=" +
                    std::to_string(actual) + " = " + std::to_string(span) +
                    (sum_overflow ? " (addition wraps)" : "") + " > MaxCount=" +
                    std::to_string(max_count) +
                    (max_is_wire ? " (wire conformance)" : " (schema capacity)"),
                pos_, "", path);
        }
    }

    void walk_union(const Type* type, const std::string& path) {
        std::uint32_t width = type->discriminant_width;
        if (width == 0) width = 4;
        if (!align_to(width, path)) return;
        std::uint64_t discriminant_offset = pos_;
        if (!can_read(width)) {
            add(AlertCode::BufferOverrun,
                "union discriminant needs " + std::to_string(width) +
                    " byte(s) at offset " + std::to_string(discriminant_offset),
                discriminant_offset, type->name, path);
            pos_ = len_;
            fatal_ = true;
            return;
        }
        std::uint64_t raw_tag = read_raw(width);
        std::int64_t tag = static_cast<std::int64_t>(raw_tag);
        if (width == 1) tag = static_cast<std::int8_t>(raw_tag);
        if (width == 2) tag = static_cast<std::int16_t>(raw_tag);
        if (width == 4) tag = static_cast<std::int32_t>(raw_tag);

        const UnionArm* selected = nullptr;
        for (const UnionArm& arm : type->arms) {
            if (arm.discriminant == tag) { selected = &arm; break; }
        }
        if (selected == nullptr && type->has_default_arm) {
            for (const UnionArm& arm : type->arms) {
                if (arm.discriminant == type->default_discriminant) {
                    selected = &arm;
                    break;
                }
            }
        }
        if (selected == nullptr) {
            std::ostringstream valid;
            for (std::size_t i = 0; i < type->arms.size(); ++i) {
                if (i) valid << ',';
                valid << type->arms[i].discriminant;
            }
            add(AlertCode::BadDiscriminant,
                "union '" + type->name + "' illegal discriminant " +
                    std::to_string(tag) + " at offset " +
                    std::to_string(discriminant_offset) + "; valid values: " +
                    valid.str(),
                discriminant_offset, type->name, path);
            fatal_ = true;
            return;
        }
        walk_inline(selected->type, path + "." +
                        (selected->label.empty()
                             ? ("arm_" + std::to_string(selected->discriminant))
                             : selected->label),
                    0);
    }

    void walk_pointer(const Type* type, const std::string& path) {
        std::uint32_t width = slot_width();
        if (!align_to(width, path)) return;
        std::uint64_t slot_offset = pos_;
        if (!can_read(width)) {
            add(AlertCode::BufferOverrun,
                "pointer referent slot needs " + std::to_string(width) +
                    " byte(s) at offset " + std::to_string(slot_offset),
                slot_offset, type->name, path);
            pos_ = len_;
            fatal_ = true;
            return;
        }
        std::uint64_t referent_id = read_raw(width);
        if (referent_id == 0) return;  // NULL pointer

        const Type* pointee = type->pointee;
        std::string signature = type_signature(pointee);
        auto existing = refs_.find(referent_id);
        if (existing == refs_.end()) {
            ReferentNode node;
            node.id = referent_id;
            node.type = pointee;
            node.signature = signature;
            node.type_name = pointee != nullptr ? pointee->name : "<unknown>";
            node.slot_offset = slot_offset;
            refs_.emplace(referent_id, std::move(node));
            tasks_.push_back(ReferentTask{referent_id, pointee,
                                          path + ".referent[" +
                                              std::to_string(referent_id) + "]"});
            if (refs_.size() > policy_.max_dag_nodes) {
                add(AlertCode::DagBombBudgetExceeded,
                    "Full/Unique referent table grew to " +
                        std::to_string(refs_.size()) + " nodes, exceeding budget " +
                        std::to_string(policy_.max_dag_nodes) +
                        " (referent-id DAG bomb)",
                    slot_offset, type->name, path);
                budget_stop_ = true;
                fatal_ = true;
                return;
            }
        } else if (existing->second.signature != signature) {
            add(AlertCode::PointerAliasTypeMismatch,
                "Referent ID " + std::to_string(referent_id) +
                    " is aliased across incompatible types: first '" +
                    existing->second.type_name + "' vs '" +
                    (pointee != nullptr ? pointee->name : "<unknown>") +
                    "' at slot offset " + std::to_string(slot_offset),
                slot_offset, type->name, path);
        }
        edges_.push_back(GraphEdge{current_ref_, referent_id, slot_offset, path,
                                   type->name});
    }

    void walk_context_handle(const Type* type, const std::string& path) {
        if (!align_to(4, path)) return;  // Attributes is u32
        std::uint64_t handle_offset = pos_;
        if (!can_read(20)) {
            add(AlertCode::BufferOverrun,
                "context handle is 20 bytes but only " +
                    std::to_string(len_ - pos_) + " remain at offset " +
                    std::to_string(handle_offset),
                handle_offset, type->name, path);
            pos_ = len_;
            fatal_ = true;
            return;
        }
        std::uint32_t attributes = static_cast<std::uint32_t>(read_raw(4));
        Uuid handle_uuid;
        for (int i = 0; i < 16; ++i) handle_uuid.bytes[i] = data_[pos_ + i];
        pos_ += 16;

        if (attributes != 0) {
            add(AlertCode::ContextHandleReservedNonZero,
                "context handle reserved Attributes field is 0x" +
                    [&] { char b[16]; std::snprintf(b, sizeof(b), "%08x", attributes); return std::string(b); }() +
                    " (MUST be zero) at offset " + std::to_string(handle_offset),
                handle_offset, type->name, path);
        }
        if (handle_uuid.is_nil()) {
            add(AlertCode::ContextHandleZeroUuid,
                "context handle UUID is all-zero at offset " +
                    std::to_string(handle_offset + 4),
                handle_offset + 4, type->name, path);
            return;
        }
        if (resolver_ != nullptr && policy_.enforce_handle_binding) {
            HandleCheck status = resolver_->check_handle(handle_uuid);
            if (status == HandleCheck::Unknown) {
                add(AlertCode::ContextHandleCrossSession,
                    "context handle " + handle_uuid.to_string() +
                        " was never issued to this auditor/session (forged handle injection)",
                    handle_offset + 4, type->name, path);
            } else if (status == HandleCheck::CrossSession) {
                add(AlertCode::ContextHandleCrossSession,
                    "context handle " + handle_uuid.to_string() +
                        " belongs to a different session (cross-session handle replay)",
                    handle_offset + 4, type->name, path);
            }
        }
    }

    void analyze_referent_graph() {
        if (edges_.empty() || refs_.empty()) return;
        std::unordered_map<std::uint64_t, std::vector<const GraphEdge*>> adjacency;
        for (const GraphEdge& edge : edges_) {
            if (refs_.find(edge.to) != refs_.end()) {
                adjacency[edge.from].push_back(&edge);
            }
        }

        std::unordered_map<std::uint64_t, int> color;  // 0 unvisited,1 active,2 done
        for (const auto& node : refs_) color[node.first] = 0;

        std::set<std::uint64_t> reported_cycle_offsets;
        std::uint64_t max_depth = 0;

        std::function<void(std::uint64_t, std::uint32_t)> dfs =
            [&](std::uint64_t node_id, std::uint32_t depth) {
                color[node_id] = 1;
                max_depth = std::max<std::uint64_t>(max_depth, depth);
                auto it = adjacency.find(node_id);
                if (it != adjacency.end()) {
                    for (const GraphEdge* edge : it->second) {
                        std::uint64_t target = edge->to;
                        int target_color = color[target];
                        if (target_color == 0) {
                            dfs(target, depth + 1);
                        } else if (target_color == 1 &&
                                   reported_cycle_offsets.insert(edge->offset).second) {
                            add(AlertCode::PointerCycle,
                                "Full/Unique pointer referent graph contains a cycle via "
                                "Referent ID " +
                                    std::to_string(node_id) + " -> " +
                                    std::to_string(target) + " at slot offset " +
                                    std::to_string(edge->offset) + " (" + edge->path +
                                    "); DAG traversal would loop",
                                edge->offset, edge->pointer_type, edge->path);
                        }
                    }
                }
                color[node_id] = 2;
            };

        for (const auto& node : refs_) {
            if (color[node.first] == 0) dfs(node.first, 1);
        }

        if (max_depth > policy_.max_pointer_depth) {
            add(AlertCode::DagBombBudgetExceeded,
                "referent chain depth " + std::to_string(max_depth) +
                    " exceeds pointer-depth budget " +
                    std::to_string(policy_.max_pointer_depth),
                0, "referent_graph", root_path_);
        }
    }

    const Type* root_;
    NdrSyntax syntax_;
    const std::uint8_t* data_;
    std::size_t len_;
    const AuditPolicy& policy_;
    std::string root_path_;
    bool little_;
    const IHandleResolver* resolver_;
    std::vector<Alert>& alerts_;

    std::size_t pos_ = 0;
    bool fatal_ = false;
    bool budget_stop_ = false;
    std::uint64_t current_ref_ = 0;

    std::unordered_map<std::uint64_t, ReferentNode> refs_;
    std::deque<ReferentTask> tasks_;
    std::vector<GraphEdge> edges_;
};

}  // namespace

std::size_t walk_ndr(const Type* root, NdrSyntax syntax,
                     const std::uint8_t* data, std::size_t len,
                     const AuditPolicy& policy, const std::string& root_path,
                     bool little_endian, const IHandleResolver* handle_resolver,
                     std::vector<Alert>& alerts) {
    NdrWalker walker(root, syntax, data, len, policy, root_path, little_endian,
                     handle_resolver, alerts);
    walker.run();
    return walker.pos();
}

}  // namespace gsb::rpc::internal
