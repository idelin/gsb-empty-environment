#include "internal.hpp"

#include <unordered_map>

namespace ebpf_verify {

Verifier::Verifier(ValidationConfig config) : config_(config) {}

ValidationResult Verifier::validate_map(
    const MapDefinition& map, bool program_requests_write) const {
    return validate_map_impl(map, config_, program_requests_write);
}

ValidationResult Verifier::validate_layout(
    const MapDefinition& map, const ValueLayout& layout) const {
    return validate_layout_impl(map, layout, config_);
}

ValidationResult Verifier::validate_access(
    const MapDefinition& map, const ValueLayout& layout,
    const MapAccessIntent& access) const {
    return validate_access_impl(map, layout, access);
}

ValidationResult Verifier::validate_accesses(
    const MapDefinition& map, const ValueLayout& layout,
    const std::vector<MapAccessIntent>& accesses) const {
    ValidationResult result;
    for (const MapAccessIntent& access : accesses) {
        result.append(validate_access_impl(map, layout, access));
    }
    return result;
}

ValidationResult Verifier::validate_tail_calls(
    const std::vector<MapDefinition>& maps,
    const std::vector<ProgramInfo>& programs,
    const std::vector<TailCallEdge>& edges) const {
    return validate_tail_calls_impl(maps, programs, edges);
}

ValidationResult Verifier::validate_all(
    const std::vector<MapDefinition>& maps,
    const std::vector<ValueLayout>& layouts,
    const std::vector<MapAccessIntent>& accesses,
    const std::vector<ProgramInfo>& programs,
    const std::vector<TailCallEdge>& edges) const {
    ValidationResult result;

    std::unordered_map<std::uint32_t, const MapDefinition*> map_by_id;
    map_by_id.reserve(maps.size());
    for (const MapDefinition& map : maps) {
        if (!map_by_id.emplace(map.id, &map).second) {
            result.add(ErrorCode::DUPLICATE_MAP_ID, map.id, kInvalidId,
                       "duplicate map identifier in policy");
            continue;
        }
        result.append(validate_map_impl(map, config_, false));
    }

    for (const ValueLayout& layout : layouts) {
        const auto it = map_by_id.find(layout.map_id);
        if (it == map_by_id.end()) {
            result.add(ErrorCode::UNKNOWN_MAP_ID, layout.map_id, kInvalidId,
                       "layout references an unregistered map");
            continue;
        }
        result.append(validate_layout_impl(*it->second, layout, config_));
    }

    for (const MapAccessIntent& access : accesses) {
        const auto map_it = map_by_id.find(access.map_id);
        if (map_it == map_by_id.end()) {
            result.add(ErrorCode::UNKNOWN_MAP_ID, access.map_id,
                       access.program_id,
                       "access references an unregistered map");
            continue;
        }
        const MapDefinition& map = *map_it->second;
        ValueLayout effective_layout;
        const ValueLayout* layout = &effective_layout;
        for (const ValueLayout& candidate : layouts) {
            if (candidate.map_id == map.id) {
                layout = &candidate;
                break;
            }
        }
        effective_layout.map_id = map.id;
        effective_layout.value_size = map.value_size;
        result.append(validate_access_impl(map, *layout, access));
    }

    result.append(validate_tail_calls_impl(maps, programs, edges));
    return result;
}

}  // namespace ebpf_verify
