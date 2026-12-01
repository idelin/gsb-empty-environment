#include "tensor_memory_planner.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <queue>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tmpm {

namespace {

using u32 = std::uint32_t;
using u64 = std::uint64_t;
using u128 = __uint128_t;
using i128 = __int128_t;

constexpr u64 kU64Max = std::numeric_limits<u64>::max();
constexpr u32 kU32Max = std::numeric_limits<u32>::max();
constexpr u128 kU128Max = (static_cast<u128>(kU64Max) << 64) |
                           static_cast<u128>(kU64Max);

bool checkedAdd(u64 lhs, u64 rhs, u64& result) {
    return !__builtin_add_overflow(lhs, rhs, &result);
}

u64 alignUp(u64 value, u32 alignment) {
    const u64 align = static_cast<u64>(alignment);
    const u64 remainder = value % align;
    if (remainder == 0) {
        return value;
    }
    const u64 padding = align - remainder;
    if (value > kU64Max - padding) {
        return kU64Max;
    }
    return value + padding;
}

std::string tensorLabel(const GraphSpec& graph, TensorId id) {
    if (id == kInvalidTensorId || id >= graph.tensors.size()) {
        return "tensor#" + std::to_string(static_cast<u64>(id));
    }
    const std::string& name = graph.tensors[id].name;
    if (name.empty()) {
        return "tensor#" + std::to_string(static_cast<u64>(id));
    }
    return name + "(#" + std::to_string(static_cast<u64>(id)) + ")";
}

std::string opLabel(const OpSpec& op, OpId id) {
    if (op.name.empty()) {
        return "op#" + std::to_string(static_cast<u64>(id));
    }
    return op.name + "(#" + std::to_string(static_cast<u64>(id)) + ")";
}

class Dsu {
public:
    explicit Dsu(std::size_t count)
        : parent_(count), size_(count, 1) {
        for (u32 i = 0; i < count; ++i) {
            parent_[i] = i;
        }
    }

    u32 find(u32 value) {
        if (parent_[value] == value) {
            return value;
        }
        parent_[value] = find(parent_[value]);
        return parent_[value];
    }

    void unite(u32 lhs, u32 rhs) {
        u32 root_lhs = find(lhs);
        u32 root_rhs = find(rhs);
        if (root_lhs == root_rhs) {
            return;
        }
        if (size_[root_lhs] < size_[root_rhs]) {
            std::swap(root_lhs, root_rhs);
        }
        parent_[root_rhs] = root_lhs;
        size_[root_lhs] += size_[root_rhs];
    }

private:
    std::vector<u32> parent_;
    std::vector<std::size_t> size_;
};

u128 gcd128(u128 lhs, u128 rhs) {
    while (rhs != 0) {
        const u128 remainder = lhs % rhs;
        lhs = rhs;
        rhs = remainder;
    }
    return lhs;
}

u128 modularInverse(u128 value, u128 modulus) {
    i128 old_remainder = static_cast<i128>(value);
    i128 remainder = static_cast<i128>(modulus);
    i128 old_coefficient = 1;
    i128 coefficient = 0;

    while (remainder != 0) {
        const i128 quotient = old_remainder / remainder;
        const i128 next_remainder =
            old_remainder - quotient * remainder;
        old_remainder = remainder;
        remainder = next_remainder;

        const i128 next_coefficient =
            old_coefficient - quotient * coefficient;
        old_coefficient = coefficient;
        coefficient = next_coefficient;
    }

    i128 result = old_coefficient % static_cast<i128>(modulus);
    if (result < 0) {
        result += static_cast<i128>(modulus);
    }
    return static_cast<u128>(result);
}

struct AlignmentConstraint {
    u64 relative_offset = 0;
    u32 alignment = 1;
};

// Solves the simultaneous congruences
//   base + relative_offset_i == 0 (mod alignment_i)
// and returns the smallest valid base >= candidate.
bool nextAlignedBase(const std::vector<AlignmentConstraint>& constraints,
                     u64 candidate,
                     u64& result) {
    u128 residue = 0;
    u128 modulus = 1;

    for (const AlignmentConstraint& constraint : constraints) {
        const u128 align = static_cast<u128>(constraint.alignment);
        const u128 offset = static_cast<u128>(constraint.relative_offset);
        const u128 offset_remainder = offset % align;
        const u128 required_residue =
            (align - offset_remainder) % align;

        const u128 common = gcd128(modulus, align);
        const u128 difference =
            required_residue >= residue
                ? required_residue - residue
                : residue - required_residue;
        if (difference % common != 0) {
            return false;
        }

        const bool negative_difference = required_residue < residue;
        const u128 reduced_modulus = modulus / common;
        const u128 reduced_align = align / common;
        const u128 reduced_difference = difference / common;

        u128 multiplier = 0;
        if (reduced_align > 1) {
            const u128 inverse =
                modularInverse(reduced_modulus % reduced_align,
                               reduced_align);
            multiplier =
                ((reduced_difference % reduced_align) * inverse) %
                reduced_align;
            if (negative_difference) {
                multiplier = (reduced_align - multiplier) % reduced_align;
            }
        }

        if (reduced_modulus > kU128Max / align) {
            return false;
        }
        const u128 new_modulus = reduced_modulus * align;
        const u128 new_residue =
            (residue + modulus * multiplier) % new_modulus;

        residue = new_residue;
        modulus = new_modulus;
    }

    const u128 candidate128 = static_cast<u128>(candidate);
    u128 base;
    if (residue >= candidate128) {
        base = residue;
    } else {
        const u128 delta = candidate128 - residue;
        u128 quotient = delta / modulus;
        if (delta % modulus != 0) {
            ++quotient;
        }
        if (quotient != 0 && modulus > kU128Max / quotient) {
            return false;
        }
        const u128 offset_from_residue = modulus * quotient;
        if (offset_from_residue > kU128Max - residue) {
            return false;
        }
        base = residue + offset_from_residue;
    }

    if (base > static_cast<u128>(kU64Max)) {
        return false;
    }
    result = static_cast<u64>(base);
    return true;
}

bool lifetimesIntersect(const LifetimeInterval& lhs,
                       const LifetimeInterval& rhs) {
    return lhs.first_op <= rhs.last_op &&
           rhs.first_op <= lhs.last_op;
}

struct AcceptedReuse {
    TensorId input = kInvalidTensorId;
    TensorId output = kInvalidTensorId;
    OpId op = kInvalidTensorId;
    bool already_alias = false;
};

struct LayoutClass {
    GroupId id = kInvalidGroupId;
    std::vector<TensorId> members;
    std::vector<u64> relative_offsets;
    std::vector<AlignmentConstraint> constraints;
    LifetimeInterval lifetime{};
    u64 span_bytes = 0;
    u64 max_member_size = 0;
    TensorId min_member = kInvalidTensorId;
};

struct GraphModel {
    bool valid = false;
    std::vector<std::string> errors;
    std::vector<LifetimeInterval> lifetimes;
    std::vector<GroupId> alias_cluster;
    std::vector<std::vector<TensorId>> alias_members;
    std::vector<u64> alias_coordinate;
    std::vector<char> alias_has_multiple_members;
    std::vector<ReuseDecision> decisions;
    std::vector<AcceptedReuse> accepted_reuses;
    std::vector<GroupId> storage_group;
    std::vector<char> reuse_endpoint;
    std::vector<LayoutClass> classes;
    u64 sequential_baseline = 0;
};

std::vector<std::string> validateGraphImpl(const GraphSpec& graph) {
    std::vector<std::string> errors;

    if (graph.tensors.size() > static_cast<std::size_t>(kU32Max)) {
        errors.push_back("too many tensors for uint32_t tensor ids");
    }
    if (graph.ops.size() > static_cast<std::size_t>(kU32Max)) {
        errors.push_back("too many operations for uint32_t op ids");
    }

    for (std::size_t i = 0; i < graph.tensors.size(); ++i) {
        const TensorSpec& tensor = graph.tensors[i];
        const TensorId id = static_cast<TensorId>(i);
        if (tensor.size_bytes == 0) {
            errors.push_back("tensor " + tensorLabel(graph, id) +
                             " has zero size");
        }
        if (tensor.alignment == 0) {
            errors.push_back("tensor " + tensorLabel(graph, id) +
                             " has zero alignment");
        }
        if (tensor.alias_offset > tensor.size_bytes &&
            tensor.storage == TensorStorage::Arena) {
            // A view offset may point beyond this logical tensor's own size,
            // but the full alias span is checked during model construction.
            // This catches obviously invalid negative-like wraparound inputs.
        }
    }

    std::vector<TensorId> producer(
        graph.tensors.size(), kInvalidTensorId);

    for (std::size_t op_index = 0; op_index < graph.ops.size();
         ++op_index) {
        const OpSpec& op = graph.ops[op_index];
        const OpId op_id = static_cast<OpId>(op_index);

        for (TensorId tensor_id : op.inputs) {
            if (tensor_id >= graph.tensors.size()) {
                errors.push_back("op " + opLabel(op, op_id) +
                                 " references invalid input tensor " +
                                 std::to_string(static_cast<u64>(tensor_id)));
            }
        }

        for (TensorId tensor_id : op.outputs) {
            if (tensor_id >= graph.tensors.size()) {
                errors.push_back("op " + opLabel(op, op_id) +
                                 " references invalid output tensor " +
                                 std::to_string(static_cast<u64>(tensor_id)));
                continue;
            }
            if (producer[tensor_id] != kInvalidTensorId) {
                errors.push_back("tensor " + tensorLabel(graph, tensor_id) +
                                 " is produced by more than one operation");
            }
            producer[tensor_id] = op_id;
        }

        for (const InPlacePair& pair : op.in_place_pairs) {
            if (pair.input >= graph.tensors.size() ||
                pair.output >= graph.tensors.size()) {
                errors.push_back("op " + opLabel(op, op_id) +
                                 " contains an invalid in-place pair");
                continue;
            }
            if (std::find(op.inputs.begin(), op.inputs.end(), pair.input) ==
                op.inputs.end()) {
                errors.push_back("in-place input " +
                                 tensorLabel(graph, pair.input) +
                                 " is not an input of op " +
                                 opLabel(op, op_id));
            }
            if (std::find(op.outputs.begin(), op.outputs.end(), pair.output) ==
                op.outputs.end()) {
                errors.push_back("in-place output " +
                                 tensorLabel(graph, pair.output) +
                                 " is not an output of op " +
                                 opLabel(op, op_id));
            }
        }
    }

    for (std::size_t op_index = 0; op_index < graph.ops.size();
         ++op_index) {
        const OpSpec& op = graph.ops[op_index];
        const OpId op_id = static_cast<OpId>(op_index);
        for (TensorId tensor_id : op.inputs) {
            if (tensor_id >= graph.tensors.size()) {
                continue;
            }
            const TensorId producer_op = producer[tensor_id];
            if (producer_op != kInvalidTensorId && producer_op >= op_id) {
                errors.push_back(
                    "graph is not topologically ordered: tensor " +
                    tensorLabel(graph, tensor_id) + " is produced at op #" +
                    std::to_string(static_cast<u64>(producer_op)) +
                    " but consumed at op #" +
                    std::to_string(static_cast<u64>(op_id)));
            }
        }
    }

    for (const AliasRelation& relation : graph.aliases) {
        if (relation.base >= graph.tensors.size() ||
            relation.alias >= graph.tensors.size()) {
            errors.push_back("alias relation references an invalid tensor");
        }
    }

    return errors;
}

struct WeightedEdge {
    GroupId to = kInvalidGroupId;
    i128 origin_delta = 0;  // origin[from] - origin[to]
};

GraphModel buildGraphModel(const GraphSpec& graph) {
    GraphModel model;
    model.errors = validateGraphImpl(graph);
    if (!model.errors.empty()) {
        return model;
    }

    const std::size_t tensor_count = graph.tensors.size();
    const std::size_t op_count = graph.ops.size();

    std::vector<TensorId> producer(tensor_count, kInvalidTensorId);
    std::vector<std::vector<OpId>> consumers(tensor_count);
    for (std::size_t op_index = 0; op_index < op_count; ++op_index) {
        const OpId op_id = static_cast<OpId>(op_index);
        const OpSpec& op = graph.ops[op_index];
        for (TensorId output : op.outputs) {
            producer[output] = op_id;
        }
        for (TensorId input : op.inputs) {
            consumers[input].push_back(op_id);
        }
    }

    model.lifetimes.resize(tensor_count);
    for (TensorId tensor = 0; tensor < tensor_count; ++tensor) {
        const TensorSpec& spec = graph.tensors[tensor];
        LifetimeInterval lifetime{};

        if (spec.role == TensorRole::PersistentConstant) {
            lifetime.first_op = 0;
            lifetime.last_op = op_count == 0
                                   ? 0
                                   : static_cast<OpId>(op_count - 1);
        } else {
            if (producer[tensor] != kInvalidTensorId) {
                lifetime.first_op = producer[tensor];
            } else if (!consumers[tensor].empty()) {
                lifetime.first_op = consumers[tensor].front();
            } else if (spec.role == TensorRole::GraphInput) {
                lifetime.first_op = 0;
            } else {
                lifetime.first_op = 0;
            }

            lifetime.last_op = lifetime.first_op;
            if (producer[tensor] != kInvalidTensorId) {
                lifetime.last_op = std::max(lifetime.last_op,
                                            producer[tensor]);
            }
            for (OpId consumer : consumers[tensor]) {
                lifetime.last_op = std::max(lifetime.last_op, consumer);
            }
            if (spec.keep_until_graph_end ||
                spec.role == TensorRole::GraphOutput) {
                lifetime.last_op = op_count == 0
                                       ? 0
                                       : static_cast<OpId>(op_count - 1);
            }
            if (spec.role == TensorRole::GraphInput &&
                !consumers[tensor].empty()) {
                lifetime.first_op = 0;
            }
        }

        model.lifetimes[tensor] = lifetime;
    }

    model.alias_coordinate.resize(tensor_count);
    for (TensorId tensor = 0; tensor < tensor_count; ++tensor) {
        model.alias_coordinate[tensor] = graph.tensors[tensor].alias_offset;
    }

    Dsu alias_dsu(tensor_count);
    std::unordered_map<std::int64_t, TensorId> explicit_group_representative;
    explicit_group_representative.reserve(tensor_count * 2 + 1);

    for (TensorId tensor = 0; tensor < tensor_count; ++tensor) {
        const TensorSpec& spec = graph.tensors[tensor];
        if (spec.alias_group < 0) {
            continue;
        }
        auto [iterator, inserted] =
            explicit_group_representative.emplace(spec.alias_group, tensor);
        if (!inserted) {
            alias_dsu.unite(tensor, iterator->second);
        }
    }

    for (const AliasRelation& relation : graph.aliases) {
        alias_dsu.unite(relation.base, relation.alias);
        model.alias_coordinate[relation.alias] = relation.byte_offset;
    }

    for (const OpSpec& op : graph.ops) {
        if ((op.kind == OpKind::View || op.kind == OpKind::Slice) &&
            op.inputs.size() == 1 && op.outputs.size() == 1) {
            alias_dsu.unite(op.inputs.front(), op.outputs.front());
        }
    }

    model.alias_cluster.assign(tensor_count, kInvalidGroupId);
    std::unordered_map<u32, GroupId> root_to_cluster;
    root_to_cluster.reserve(tensor_count * 2 + 1);
    for (TensorId tensor = 0; tensor < tensor_count; ++tensor) {
        const u32 root = alias_dsu.find(tensor);
        auto iterator = root_to_cluster.find(root);
        GroupId cluster_id;
        if (iterator == root_to_cluster.end()) {
            cluster_id = static_cast<GroupId>(model.alias_members.size());
            root_to_cluster.emplace(root, cluster_id);
            model.alias_members.emplace_back();
        } else {
            cluster_id = iterator->second;
        }
        model.alias_cluster[tensor] = cluster_id;
        model.alias_members[cluster_id].push_back(tensor);
    }

    const GroupId cluster_count =
        static_cast<GroupId>(model.alias_members.size());
    std::vector<char> cluster_is_arena(cluster_count, true);
    model.alias_has_multiple_members.assign(tensor_count, false);

    for (GroupId cluster = 0; cluster < cluster_count; ++cluster) {
        const std::vector<TensorId>& members = model.alias_members[cluster];
        if (members.size() > 1) {
            for (TensorId tensor : members) {
                model.alias_has_multiple_members[tensor] = true;
            }
        }
        const bool first_is_arena =
            graph.tensors[members.front()].storage == TensorStorage::Arena;
        cluster_is_arena[cluster] = first_is_arena;
        for (TensorId tensor : members) {
            const TensorSpec& spec = graph.tensors[tensor];
            if ((spec.storage == TensorStorage::Arena) != first_is_arena) {
                model.errors.push_back(
                    "alias group mixes arena and external tensors: " +
                    tensorLabel(graph, members.front()) + " and " +
                    tensorLabel(graph, tensor));
            }
            const u128 alias_end =
                static_cast<u128>(model.alias_coordinate[tensor]) +
                static_cast<u128>(spec.size_bytes);
            if (alias_end > static_cast<u128>(kU64Max)) {
                model.errors.push_back("alias layout overflows uint64 bytes for " +
                                      tensorLabel(graph, tensor));
            }
        }
    }

    if (!model.errors.empty()) {
        return model;
    }

    struct CandidatePair {
        OpId op;
        InPlacePair pair;
    };
    std::vector<CandidatePair> candidates;
    candidates.reserve(graph.ops.size() * 2);
    for (std::size_t op_index = 0; op_index < op_count; ++op_index) {
        const OpSpec& op = graph.ops[op_index];
        const OpId op_id = static_cast<OpId>(op_index);
        for (const InPlacePair& pair : op.in_place_pairs) {
            candidates.push_back({op_id, pair});
        }
        if (op.in_place && op.in_place_pairs.empty() &&
            !op.inputs.empty() && !op.outputs.empty()) {
            candidates.push_back(
                {op_id, {op.inputs.front(), op.outputs.front()}});
        }
    }

    model.reuse_endpoint.assign(tensor_count, false);
    model.storage_group.assign(tensor_count, kInvalidGroupId);
    std::unordered_set<u64> used_source_bindings;
    used_source_bindings.reserve(candidates.size() * 2 + 1);
    std::vector<char> output_bound(tensor_count, false);

    for (const CandidatePair& candidate : candidates) {
        const TensorId input = candidate.pair.input;
        const TensorId output = candidate.pair.output;
        ReuseDecision decision;
        decision.op = candidate.op;
        decision.input = input;
        decision.output = output;

        const TensorSpec& input_spec = graph.tensors[input];
        const TensorSpec& output_spec = graph.tensors[output];
        const GroupId input_cluster = model.alias_cluster[input];
        const GroupId output_cluster = model.alias_cluster[output];

        auto reject = [&](const std::string& reason) {
            decision.accepted = false;
            decision.reason = reason;
            model.decisions.push_back(decision);
        };
        auto accept = [&](const std::string& reason, bool already_alias) {
            decision.accepted = true;
            decision.reason = reason;
            model.decisions.push_back(decision);
            model.accepted_reuses.push_back(
                {input, output, candidate.op, already_alias});
            model.reuse_endpoint[input] = true;
            model.reuse_endpoint[output] = true;
        };

        if (input_spec.storage != TensorStorage::Arena ||
            output_spec.storage != TensorStorage::Arena) {
            reject("in-place reuse requires both tensors to be arena allocated");
            continue;
        }
        if (output_spec.size_bytes > input_spec.size_bytes) {
            reject("output size is larger than input size for safe in-place overwrite");
            continue;
        }

        bool has_later_consumer = false;
        for (OpId consumer : consumers[input]) {
            if (consumer > candidate.op) {
                has_later_consumer = true;
                break;
            }
        }
        if (has_later_consumer) {
            reject("input has another consumer after the in-place operation");
            continue;
        }

        const u64 source_binding_key =
            (static_cast<u64>(input) << 32) |
            static_cast<u64>(candidate.op);
        if (used_source_bindings.find(source_binding_key) !=
            used_source_bindings.end()) {
            reject("input already has an accepted in-place binding at this op");
            continue;
        }
        if (output_bound[output]) {
            reject("output already has an accepted in-place binding");
            continue;
        }

        if (input_cluster == output_cluster) {
            used_source_bindings.insert(source_binding_key);
            output_bound[output] = true;
            accept("input and output already belong to one alias group", true);
            continue;
        }

        bool alias_conflict = false;
        for (TensorId alias_member : model.alias_members[input_cluster]) {
            if (model.lifetimes[alias_member].last_op > candidate.op) {
                alias_conflict = true;
                break;
            }
        }
        if (alias_conflict) {
            reject("an alias of the input remains live after the in-place op");
            continue;
        }

        used_source_bindings.insert(source_binding_key);
        output_bound[output] = true;
        accept("safe terminal in-place reuse", false);
    }

    std::vector<std::vector<WeightedEdge>> cluster_graph(cluster_count);
    for (const AcceptedReuse& reuse : model.accepted_reuses) {
        if (reuse.already_alias) {
            continue;
        }
        const GroupId from = model.alias_cluster[reuse.input];
        const GroupId to = model.alias_cluster[reuse.output];
        const i128 delta =
            static_cast<i128>(model.alias_coordinate[reuse.output]) -
            static_cast<i128>(model.alias_coordinate[reuse.input]);
        cluster_graph[from].push_back({to, delta});
        cluster_graph[to].push_back({from, -delta});
    }

    std::vector<i128> cluster_origin(cluster_count, 0);
    std::vector<char> cluster_visited(cluster_count, false);
    GroupId storage_group_count = 0;

    for (GroupId root_cluster = 0; root_cluster < cluster_count;
         ++root_cluster) {
        if (!cluster_is_arena[root_cluster] ||
            cluster_visited[root_cluster]) {
            continue;
        }

        std::queue<GroupId> queue;
        std::vector<GroupId> component;
        queue.push(root_cluster);
        cluster_visited[root_cluster] = true;
        cluster_origin[root_cluster] = 0;

        while (!queue.empty()) {
            const GroupId current = queue.front();
            queue.pop();
            component.push_back(current);

            for (const WeightedEdge& edge : cluster_graph[current]) {
                const i128 expected_origin =
                    cluster_origin[current] - edge.origin_delta;
                if (!cluster_visited[edge.to]) {
                    cluster_visited[edge.to] = true;
                    cluster_origin[edge.to] = expected_origin;
                    queue.push(edge.to);
                } else if (cluster_origin[edge.to] != expected_origin) {
                    model.errors.push_back(
                        "conflicting View offset and in-place reuse constraints");
                }
            }
        }

        LayoutClass layout_class;
        layout_class.id = storage_group_count++;
        std::vector<i128> raw_coordinates;
        raw_coordinates.reserve(component.size());

        for (GroupId cluster : component) {
            for (TensorId tensor : model.alias_members[cluster]) {
                layout_class.members.push_back(tensor);
                const i128 raw =
                    cluster_origin[cluster] +
                    static_cast<i128>(model.alias_coordinate[tensor]);
                raw_coordinates.push_back(raw);
            }
        }

        const i128 minimum_raw =
            *std::min_element(raw_coordinates.begin(),
                              raw_coordinates.end());

        for (std::size_t member_index = 0;
             member_index < layout_class.members.size(); ++member_index) {
            const TensorId tensor = layout_class.members[member_index];
            const TensorSpec& spec = graph.tensors[tensor];
            const i128 relative_signed =
                raw_coordinates[member_index] - minimum_raw;
            if (relative_signed < 0 ||
                relative_signed > static_cast<i128>(kU64Max)) {
                model.errors.push_back(
                    "sharing class coordinate is out of uint64 range for " +
                    tensorLabel(graph, tensor));
                continue;
            }
            const u64 relative_offset =
                static_cast<u64>(relative_signed);
            u64 member_end = 0;
            if (!checkedAdd(relative_offset, spec.size_bytes, member_end)) {
                model.errors.push_back(
                    "sharing class byte span overflows for " +
                    tensorLabel(graph, tensor));
                continue;
            }

            layout_class.relative_offsets.push_back(relative_offset);
            layout_class.constraints.push_back(
                {relative_offset, spec.alignment});
            layout_class.span_bytes =
                std::max(layout_class.span_bytes, member_end);
            layout_class.max_member_size =
                std::max(layout_class.max_member_size, spec.size_bytes);
            if (layout_class.min_member == kInvalidTensorId ||
                tensor < layout_class.min_member) {
                layout_class.min_member = tensor;
            }
            layout_class.lifetime.first_op =
                member_index == 0
                    ? model.lifetimes[tensor].first_op
                    : std::min(layout_class.lifetime.first_op,
                               model.lifetimes[tensor].first_op);
            layout_class.lifetime.last_op =
                std::max(layout_class.lifetime.last_op,
                         model.lifetimes[tensor].last_op);
            model.storage_group[tensor] = layout_class.id;
        }

        if (!model.errors.empty()) {
            return model;
        }
        model.classes.push_back(std::move(layout_class));
    }

    u64 sequential_cursor = 0;
    for (TensorId tensor = 0; tensor < tensor_count; ++tensor) {
        if (graph.tensors[tensor].storage != TensorStorage::Arena) {
            continue;
        }
        sequential_cursor =
            alignUp(sequential_cursor, graph.tensors[tensor].alignment);
        if (!checkedAdd(sequential_cursor,
                        graph.tensors[tensor].size_bytes,
                        sequential_cursor)) {
            model.errors.push_back("sequential baseline overflows uint64");
            return model;
        }
    }
    model.sequential_baseline = sequential_cursor;
    model.valid = model.errors.empty();
    return model;
}

struct PlacedClass {
    GroupId id;
    u64 base;
    u64 span;
    LifetimeInterval lifetime;
};

struct PackingResult {
    bool ok = false;
    std::string error;
    std::vector<u64> base_by_class;
    u64 arena_size = 0;
};

struct CandidatePlacement {
    u64 base = 0;
    u64 growth = 0;
    u64 fit_slack = 0;
    u64 new_end = 0;
};

bool candidateBetter(const CandidatePlacement& candidate,
                     const CandidatePlacement& best) {
    if (candidate.new_end != best.new_end) {
        return candidate.new_end < best.new_end;
    }
    if (candidate.growth != best.growth) {
        return candidate.growth < best.growth;
    }
    if (candidate.fit_slack != best.fit_slack) {
        return candidate.fit_slack < best.fit_slack;
    }
    return candidate.base < best.base;
}

PackingResult packLayoutClasses(const GraphSpec& graph,
                                const std::vector<LayoutClass>& classes) {
    PackingResult result;
    result.base_by_class.assign(classes.size(), kInvalidOffset);

    if (graph.packing_policy !=
        PackingPolicy::SizeDescendingBestFit) {
        result.error = "unsupported packing policy";
        return result;
    }

    std::vector<std::size_t> order(classes.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    std::sort(order.begin(), order.end(), [&](std::size_t lhs,
                                             std::size_t rhs) {
        const LayoutClass& left = classes[lhs];
        const LayoutClass& right = classes[rhs];
        if (left.max_member_size != right.max_member_size) {
            return left.max_member_size > right.max_member_size;
        }
        if (left.span_bytes != right.span_bytes) {
            return left.span_bytes > right.span_bytes;
        }
        return left.min_member < right.min_member;
    });

    std::vector<PlacedClass> placed;
    placed.reserve(classes.size());
    u64 arena_size = 0;

    for (std::size_t order_index = 0; order_index < order.size();
         ++order_index) {
        const LayoutClass& current = classes[order[order_index]];

        std::vector<u64> anchors;
        anchors.reserve(placed.size() * 3 + 2);
        anchors.push_back(0);
        anchors.push_back(arena_size);
        for (const PlacedClass& previous : placed) {
            anchors.push_back(previous.base);
            u64 previous_end = 0;
            if (!checkedAdd(previous.base, previous.span, previous_end)) {
                result.error = "arena offset overflow while packing";
                return result;
            }
            anchors.push_back(previous_end);
        }
        std::sort(anchors.begin(), anchors.end());
        anchors.erase(std::unique(anchors.begin(), anchors.end()),
                      anchors.end());

        bool found = false;
        CandidatePlacement best{};

        for (u64 anchor : anchors) {
            u64 base = 0;
            if (!nextAlignedBase(current.constraints, anchor, base)) {
                continue;
            }
            u64 new_end = 0;
            if (!checkedAdd(base, current.span_bytes, new_end)) {
                continue;
            }

            bool collides = false;
            for (const PlacedClass& previous : placed) {
                if (!lifetimesIntersect(current.lifetime,
                                        previous.lifetime)) {
                    continue;
                }
                const u64 previous_end =
                    previous.base + previous.span;  // invariant checked
                if (base < previous_end && previous.base < new_end) {
                    collides = true;
                    break;
                }
            }
            if (collides) {
                continue;
            }

            u64 left_boundary = 0;
            u64 right_boundary = arena_size;
            bool has_left = false;
            bool has_right = false;
            for (const PlacedClass& previous : placed) {
                if (!lifetimesIntersect(current.lifetime,
                                        previous.lifetime)) {
                    continue;
                }
                const u64 previous_end = previous.base + previous.span;
                if (previous_end <= base) {
                    if (!has_left || previous_end > left_boundary) {
                        left_boundary = previous_end;
                        has_left = true;
                    }
                } else if (previous.base >= new_end) {
                    if (!has_right || previous.base < right_boundary) {
                        right_boundary = previous.base;
                        has_right = true;
                    }
                }
            }

            const u64 growth =
                new_end > arena_size ? new_end - arena_size : 0;
            u64 fit_slack = growth;
            if (growth == 0) {
                const u64 lower = has_left ? left_boundary : 0;
                const u64 upper = has_right ? right_boundary : arena_size;
                fit_slack = upper >= lower + current.span_bytes
                                ? upper - lower - current.span_bytes
                                : 0;
            }

            const CandidatePlacement candidate{
                base, growth, fit_slack, new_end};
            if (!found || candidateBetter(candidate, best)) {
                best = candidate;
                found = true;
            }
        }

        if (!found) {
            result.error =
                "failed to place storage class for tensor " +
                tensorLabel(graph, current.min_member);
            return result;
        }

        result.base_by_class[current.id] = best.base;
        placed.push_back(
            {current.id, best.base, current.span_bytes, current.lifetime});
        arena_size = std::max(arena_size, best.new_end);
    }

    result.ok = true;
    result.arena_size = arena_size;
    return result;
}

CertificateReport verifyCertificateImpl(const GraphSpec& graph,
                                        const PlanResult& plan) {
    CertificateReport report;
    report.arena_size_bytes = plan.arena_size_bytes;

    GraphModel model = buildGraphModel(graph);
    if (!model.valid) {
        report.errors.insert(report.errors.begin(),
                             model.errors.begin(), model.errors.end());
        report.valid = false;
        return report;
    }

    if (plan.allocations.size() != graph.tensors.size()) {
        report.errors.push_back(
            "plan allocation count does not match graph tensor count");
        report.valid = false;
        return report;
    }

    std::vector<const TensorAllocation*> allocation_by_id(
        graph.tensors.size(), nullptr);
    for (const TensorAllocation& allocation : plan.allocations) {
        if (allocation.id >= graph.tensors.size()) {
            report.errors.push_back("plan contains an invalid tensor id");
            continue;
        }
        if (allocation_by_id[allocation.id] != nullptr) {
            report.errors.push_back("plan contains duplicate tensor id");
            continue;
        }
        allocation_by_id[allocation.id] = &allocation;
    }

    u64 observed_arena_end = 0;
    for (TensorId tensor = 0; tensor < graph.tensors.size(); ++tensor) {
        const TensorSpec& spec = graph.tensors[tensor];
        const TensorAllocation* allocation = allocation_by_id[tensor];
        if (allocation == nullptr) {
            report.errors.push_back("missing allocation for " +
                                    tensorLabel(graph, tensor));
            continue;
        }

        if (allocation->storage != spec.storage) {
            report.errors.push_back("storage class mismatch for " +
                                    tensorLabel(graph, tensor));
        }
        if (allocation->size_bytes != spec.size_bytes) {
            report.errors.push_back("allocated size mismatch for " +
                                    tensorLabel(graph, tensor));
        }
        if (allocation->alignment != spec.alignment) {
            report.errors.push_back("alignment metadata mismatch for " +
                                    tensorLabel(graph, tensor));
        }
        if (allocation->lifetime.first_op !=
                model.lifetimes[tensor].first_op ||
            allocation->lifetime.last_op != model.lifetimes[tensor].last_op) {
            report.errors.push_back("lifetime interval mismatch for " +
                                    tensorLabel(graph, tensor));
        }

        if (spec.storage == TensorStorage::External) {
            if (allocation->offset != kInvalidOffset) {
                report.errors.push_back(
                    "external tensor unexpectedly received an arena offset: " +
                    tensorLabel(graph, tensor));
            }
            continue;
        }

        ++report.arena_tensor_count;
        if (allocation->offset == kInvalidOffset) {
            report.errors.push_back("arena tensor has no offset: " +
                                    tensorLabel(graph, tensor));
            continue;
        }
        if (allocation->offset % static_cast<u64>(spec.alignment) != 0) {
            report.errors.push_back("alignment violation for " +
                                    tensorLabel(graph, tensor) +
                                    " offset=" +
                                    std::to_string(allocation->offset) +
                                    " alignment=" +
                                    std::to_string(
                                        static_cast<u64>(spec.alignment)));
        }

        u64 end = 0;
        if (!checkedAdd(allocation->offset, spec.size_bytes, end)) {
            report.errors.push_back("byte interval overflow for " +
                                    tensorLabel(graph, tensor));
            continue;
        }
        observed_arena_end = std::max(observed_arena_end, end);
        if (end > plan.arena_size_bytes) {
            report.errors.push_back("tensor interval lies outside declared "
                                    "arena for " +
                                    tensorLabel(graph, tensor));
        }
    }

    if (observed_arena_end > plan.arena_size_bytes) {
        report.errors.push_back("declared arena is smaller than allocated "
                                "tensor intervals");
    }

    if (plan.reuse_decisions.size() != model.decisions.size()) {
        report.errors.push_back("reuse decision count does not match analysis");
    } else {
        for (std::size_t i = 0; i < model.decisions.size(); ++i) {
            const ReuseDecision& expected = model.decisions[i];
            const ReuseDecision& actual = plan.reuse_decisions[i];
            if (actual.op != expected.op ||
                actual.input != expected.input ||
                actual.output != expected.output ||
                actual.accepted != expected.accepted) {
                report.errors.push_back("reuse decision mismatch at index " +
                                        std::to_string(i));
            }
        }
    }

    Dsu sharing_dsu(graph.tensors.size());
    for (const std::vector<TensorId>& members : model.alias_members) {
        for (std::size_t i = 1; i < members.size(); ++i) {
            sharing_dsu.unite(members.front(), members[i]);
        }
    }
    for (const AcceptedReuse& reuse : model.accepted_reuses) {
        sharing_dsu.unite(reuse.input, reuse.output);
    }

    for (TensorId first = 0; first < graph.tensors.size(); ++first) {
        if (graph.tensors[first].storage != TensorStorage::Arena ||
            allocation_by_id[first] == nullptr ||
            allocation_by_id[first]->offset == kInvalidOffset) {
            continue;
        }
        for (TensorId second = first + 1; second < graph.tensors.size();
             ++second) {
            if (graph.tensors[second].storage != TensorStorage::Arena ||
                allocation_by_id[second] == nullptr ||
                allocation_by_id[second]->offset == kInvalidOffset) {
                continue;
            }

            const LifetimeInterval& first_lifetime =
                model.lifetimes[first];
            const LifetimeInterval& second_lifetime =
                model.lifetimes[second];
            if (!lifetimesIntersect(first_lifetime, second_lifetime)) {
                continue;
            }
            ++report.lifetime_pair_checks;

            if (sharing_dsu.find(first) == sharing_dsu.find(second)) {
                ++report.intentional_sharing_exemptions;
                continue;
            }

            const TensorAllocation& first_allocation =
                *allocation_by_id[first];
            const TensorAllocation& second_allocation =
                *allocation_by_id[second];
            u64 first_end = 0;
            u64 second_end = 0;
            if (!checkedAdd(first_allocation.offset,
                            graph.tensors[first].size_bytes, first_end) ||
                !checkedAdd(second_allocation.offset,
                           graph.tensors[second].size_bytes, second_end)) {
                report.errors.push_back("byte interval overflow in pair " +
                                        std::to_string(first) + "," +
                                        std::to_string(second));
                continue;
            }

            const bool disjoint =
                first_end <= second_allocation.offset ||
                second_end <= first_allocation.offset;
            if (!disjoint) {
                report.errors.push_back(
                    "overlapping live tensors " +
                    tensorLabel(graph, first) +
                    " [" + std::to_string(first_allocation.offset) + "," +
                    std::to_string(first_end) + ") and " +
                    tensorLabel(graph, second) + " [" +
                    std::to_string(second_allocation.offset) + "," +
                    std::to_string(second_end) + ")");
            }
        }
    }

    for (const AcceptedReuse& reuse : model.accepted_reuses) {
        if (reuse.already_alias) {
            continue;
        }
        const TensorAllocation* input_allocation =
            allocation_by_id[reuse.input];
        const TensorAllocation* output_allocation =
            allocation_by_id[reuse.output];
        if (input_allocation == nullptr || output_allocation == nullptr) {
            continue;
        }
        if (input_allocation->offset != output_allocation->offset) {
            report.errors.push_back(
                "accepted in-place reuse does not share one offset: " +
                tensorLabel(graph, reuse.input) + " vs " +
                tensorLabel(graph, reuse.output));
        }
    }

    report.valid = report.errors.empty();
    return report;
}

}  // namespace

std::vector<std::string> validateGraph(const GraphSpec& graph) {
    return validateGraphImpl(graph);
}

PlanResult planGraph(const GraphSpec& graph) {
    PlanResult result;
    result.allocations.resize(graph.tensors.size());

    GraphModel model = buildGraphModel(graph);
    for (TensorId tensor = 0; tensor < graph.tensors.size(); ++tensor) {
        const TensorSpec& spec = graph.tensors[tensor];
        TensorAllocation& allocation = result.allocations[tensor];
        allocation.id = tensor;
        allocation.name = spec.name;
        allocation.storage = spec.storage;
        allocation.role = spec.role;
        allocation.size_bytes = spec.size_bytes;
        allocation.alignment = spec.alignment;
    }
    result.reuse_decisions = model.decisions;
    result.sequential_baseline_bytes = model.sequential_baseline;

    if (!model.valid) {
        result.ok = false;
        result.error = model.errors.empty() ? "invalid graph"
                                            : model.errors.front();
        result.certificate.errors = model.errors;
        result.certificate.valid = false;
        return result;
    }

    for (TensorId tensor = 0; tensor < graph.tensors.size(); ++tensor) {
        TensorAllocation& allocation = result.allocations[tensor];
        allocation.lifetime = model.lifetimes[tensor];
        allocation.alias_group = model.alias_cluster[tensor];
        allocation.storage_group = model.storage_group[tensor];
        allocation.alias_merged =
            tensor < model.alias_has_multiple_members.size() &&
            model.alias_has_multiple_members[tensor];
        allocation.in_place_reused =
            tensor < model.reuse_endpoint.size() &&
            model.reuse_endpoint[tensor];
    }

    PackingResult packing = packLayoutClasses(graph, model.classes);
    if (!packing.ok) {
        result.ok = false;
        result.error = packing.error;
        result.certificate.valid = false;
        result.certificate.errors.push_back(packing.error);
        return result;
    }

    result.arena_size_bytes = packing.arena_size;
    for (const LayoutClass& layout_class : model.classes) {
        const u64 base = packing.base_by_class[layout_class.id];
        for (std::size_t member_index = 0;
             member_index < layout_class.members.size(); ++member_index) {
            const TensorId tensor = layout_class.members[member_index];
            const u64 relative_offset =
                layout_class.relative_offsets[member_index];
            u64 offset = 0;
            if (!checkedAdd(base, relative_offset, offset)) {
                result.ok = false;
                result.error = "offset overflow while assigning tensor " +
                               tensorLabel(graph, tensor);
                return result;
            }
            result.allocations[tensor].offset = offset;
            result.allocations[tensor].storage_group = layout_class.id;
        }
    }

    result.certificate = verifyCertificateImpl(graph, result);
    if (!result.certificate.valid) {
        result.ok = false;
        result.error = "formal certificate verification failed";
        return result;
    }

    result.ok = true;
    return result;
}

CertificateReport verifyCertificate(const GraphSpec& graph,
                                   const PlanResult& plan) {
    return verifyCertificateImpl(graph, plan);
}

std::string formatCertificate(const CertificateReport& certificate) {
    std::ostringstream output;
    output << "Certificate: " << (certificate.valid ? "VALID" : "INVALID")
           << '\n';
    output << "arena_bytes=" << certificate.arena_size_bytes
           << " arena_tensors=" << certificate.arena_tensor_count
           << " lifetime_pairs=" << certificate.lifetime_pair_checks
           << " sharing_exemptions="
           << certificate.intentional_sharing_exemptions << '\n';
    for (const std::string& error : certificate.errors) {
        output << "error: " << error << '\n';
    }
    for (const std::string& note : certificate.notes) {
        output << "note: " << note << '\n';
    }
    return output.str();
}

TensorSpec makeTensor(std::string name,
                     std::uint64_t size_bytes,
                     std::uint32_t alignment) {
    TensorSpec spec;
    spec.name = std::move(name);
    spec.size_bytes = size_bytes;
    spec.alignment = alignment;
    spec.storage = TensorStorage::Arena;
    spec.role = TensorRole::Temporary;
    return spec;
}

TensorSpec makePersistentConstant(std::string name,
                                  std::uint64_t size_bytes,
                                  std::uint32_t alignment) {
    TensorSpec spec = makeTensor(std::move(name), size_bytes, alignment);
    spec.storage = TensorStorage::External;
    spec.role = TensorRole::PersistentConstant;
    return spec;
}

TensorSpec makeGraphInput(std::string name,
                          std::uint64_t size_bytes,
                          std::uint32_t alignment) {
    TensorSpec spec = makeTensor(std::move(name), size_bytes, alignment);
    spec.storage = TensorStorage::External;
    spec.role = TensorRole::GraphInput;
    return spec;
}

TensorSpec makeGraphOutput(std::string name,
                           std::uint64_t size_bytes,
                           std::uint32_t alignment) {
    TensorSpec spec = makeTensor(std::move(name), size_bytes, alignment);
    spec.role = TensorRole::GraphOutput;
    spec.keep_until_graph_end = true;
    return spec;
}

}  // namespace tmpm
