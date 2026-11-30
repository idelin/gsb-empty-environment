#include "internal.hpp"

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ebpf_verify {

namespace {

struct GraphNode {
    std::uint32_t map_id = kInvalidId;
    std::uint32_t callee = kInvalidId;
};

}  // namespace

ValidationResult validate_tail_calls_impl(
    const std::vector<MapDefinition>& maps,
    const std::vector<ProgramInfo>& programs,
    const std::vector<TailCallEdge>& edges) {
    ValidationResult result;

    std::unordered_map<std::uint32_t, const MapDefinition*> map_by_id;
    map_by_id.reserve(maps.size());
    for (const MapDefinition& map : maps) {
        if (!map_by_id.emplace(map.id, &map).second) {
            result.add(ErrorCode::DUPLICATE_MAP_ID, map.id, kInvalidId,
                       "duplicate map identifier in policy");
        }
    }

    std::unordered_map<std::uint32_t, const ProgramInfo*> program_by_id;
    program_by_id.reserve(programs.size());
    for (const ProgramInfo& program : programs) {
        if (!program_by_id.emplace(program.id, &program).second) {
            result.add(ErrorCode::UNKNOWN_PROGRAM_ID, kInvalidId, program.id,
                       "duplicate program identifier in policy");
        }
    }

    std::unordered_map<std::uint32_t, std::vector<GraphNode>> adjacency;
    adjacency.reserve(programs.size());

    for (const TailCallEdge& edge : edges) {
        const auto caller_it = program_by_id.find(edge.caller_program_id);
        if (caller_it == program_by_id.end()) {
            result.add(ErrorCode::UNKNOWN_PROGRAM_ID, kInvalidId,
                       edge.caller_program_id,
                       "tail-call caller program is not registered");
            continue;
        }

        const auto callee_it = program_by_id.find(edge.callee_program_id);
        if (callee_it == program_by_id.end()) {
            result.add(ErrorCode::UNKNOWN_PROGRAM_ID, kInvalidId,
                       edge.callee_program_id,
                       "tail-call callee program is not registered");
            continue;
        }

        const auto map_it = map_by_id.find(edge.prog_array_map_id);
        if (map_it == map_by_id.end()) {
            result.add(ErrorCode::UNKNOWN_MAP_ID, edge.prog_array_map_id,
                       edge.caller_program_id,
                       "tail-call references an unregistered map");
            continue;
        }

        const MapDefinition& target_map = *map_it->second;
        if (target_map.type != MapType::PROG_ARRAY) {
            result.add(ErrorCode::TAIL_CALL_TARGET_NOT_PROG_ARRAY,
                       target_map.id, edge.caller_program_id,
                       "bpf_tail_call requires a BPF_MAP_TYPE_PROG_ARRAY");
            continue;
        }

        if (edge.index >= target_map.max_entries) {
            result.add(ErrorCode::TAIL_CALL_INDEX_OUT_OF_BOUNDS,
                       target_map.id, edge.caller_program_id,
                       "tail-call index is outside PROG_ARRAY max_entries");
            continue;
        }

        const ProgramInfo& caller = *caller_it->second;
        const ProgramInfo& callee = *callee_it->second;

        if (caller.tenant != callee.tenant) {
            result.add(ErrorCode::CROSS_TENANT_TAIL_CALL, target_map.id,
                       caller.id,
                       "tail-call crosses tenant isolation boundary");
        }
        if (callee.privilege_level > caller.privilege_level) {
            result.add(ErrorCode::PRIVILEGE_ESCALATION, target_map.id,
                       caller.id,
                       "low-privilege program cannot tail-call a "
                       "high-privilege program");
        }
        if (caller.tenant != target_map.owner_tenant) {
            result.add(ErrorCode::CROSS_TENANT_TAIL_CALL, target_map.id,
                       caller.id,
                       "program cannot tail-call through another tenant's "
                       "PROG_ARRAY");
        }

        adjacency[edge.caller_program_id].push_back(
            GraphNode{target_map.id, edge.callee_program_id});
    }

    enum class VisitState : std::uint8_t { UNSEEN, ACTIVE, DONE };
    std::unordered_map<std::uint32_t, VisitState> state;
    state.reserve(programs.size());
    for (const ProgramInfo& program : programs) {
        state.emplace(program.id, VisitState::UNSEEN);
    }

    bool cycle_found = false;
    std::function<void(std::uint32_t)> detect_cycle =
        [&](std::uint32_t node) {
            state[node] = VisitState::ACTIVE;
            const auto neighbors = adjacency.find(node);
            if (neighbors != adjacency.end()) {
                for (const GraphNode& next : neighbors->second) {
                    const VisitState next_state =
                        state.count(next.callee) == 0
                            ? VisitState::DONE
                            : state[next.callee];
                    if (next_state == VisitState::ACTIVE) {
                        cycle_found = true;
                        result.add(ErrorCode::TAIL_CALL_RECURSION_CYCLE,
                                   next.map_id, node,
                                   "static tail-call graph contains a "
                                   "cross-map recursion cycle");
                    } else if (next_state == VisitState::UNSEEN) {
                        detect_cycle(next.callee);
                    }
                }
            }
            state[node] = VisitState::DONE;
        };

    for (const ProgramInfo& program : programs) {
        if (state[program.id] == VisitState::UNSEEN) {
            detect_cycle(program.id);
        }
    }

    if (!cycle_found) {
        std::unordered_map<std::uint32_t, std::uint32_t> longest;
        longest.reserve(programs.size());
        std::function<std::uint32_t(std::uint32_t)> longest_path =
            [&](std::uint32_t node) -> std::uint32_t {
                const auto memoized = longest.find(node);
                if (memoized != longest.end()) {
                    return memoized->second;
                }
                std::uint32_t best = 0;
                const auto neighbors = adjacency.find(node);
                if (neighbors != adjacency.end()) {
                    for (const GraphNode& next : neighbors->second) {
                        if (program_by_id.count(next.callee) == 0) {
                            continue;
                        }
                        const std::uint32_t candidate =
                            longest_path(next.callee) + 1u;
                        if (candidate > best) {
                            best = candidate;
                        }
                    }
                }
                longest.emplace(node, best);
                return best;
            };

        for (const ProgramInfo& program : programs) {
            const std::uint32_t depth = longest_path(program.id);
            if (depth > kMaxTailCalls) {
                result.add(ErrorCode::TAIL_CALL_DEPTH_EXCEEDED, kInvalidId,
                           program.id,
                           "static tail-call chain performs more than 33 "
                           "calls");
            }
        }
    }

    return result;
}

}  // namespace ebpf_verify
