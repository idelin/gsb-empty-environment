#include "internal.hpp"

#include <string>

namespace ebpf_verify {

namespace {

const char* kind_name(SpecialKind kind) {
    switch (kind) {
        case SpecialKind::SPIN_LOCK:
            return "bpf_spin_lock";
        case SpecialKind::TIMER:
            return "bpf_timer";
        case SpecialKind::KPTR:
            return "bpf_kptr";
    }
    return "unknown_special_field";
}

std::uint32_t required_alignment(SpecialKind kind) {
    switch (kind) {
        case SpecialKind::SPIN_LOCK:
            return 4u;
        case SpecialKind::TIMER:
        case SpecialKind::KPTR:
            return 8u;
    }
    return 1u;
}

std::uint32_t default_size(SpecialKind kind,
                           const ValidationConfig& config) {
    switch (kind) {
        case SpecialKind::SPIN_LOCK:
            return config.spin_lock_size;
        case SpecialKind::TIMER:
            return config.timer_size;
        case SpecialKind::KPTR:
            return config.kptr_size;
    }
    return 0u;
}

bool special_field_forbidden(MapType map_type, SpecialKind kind) {
    if (kind == SpecialKind::KPTR) {
        return false;
    }
    return map_type == MapType::PERCPU_HASH ||
           map_type == MapType::PERCPU_ARRAY ||
           map_type == MapType::RINGBUF ||
           map_type == MapType::PROG_ARRAY;
}

}  // namespace

ValidationResult validate_layout_impl(const MapDefinition& map,
                                      const ValueLayout& layout,
                                      const ValidationConfig& config) {
    ValidationResult result;

    if (layout.map_id != map.id) {
        result.add(ErrorCode::UNKNOWN_MAP_ID, layout.map_id, kInvalidId,
                   "layout is not attached to the validated map");
        return result;
    }

    if (layout.value_size != map.value_size) {
        result.add(ErrorCode::LAYOUT_VALUE_SIZE_MISMATCH, map.id, kInvalidId,
                   "layout value_size does not match map value_size");
    }

    struct ResolvedField {
        SpecialKind kind;
        std::uint64_t begin;
        std::uint64_t end;
    };
    std::vector<ResolvedField> resolved;
    resolved.reserve(layout.fields.size());

    for (const SpecialField& field : layout.fields) {
        if (special_field_forbidden(map.type, field.kind)) {
            result.add(ErrorCode::SPECIAL_FIELD_FORBIDDEN_IN_MAP, map.id,
                       kInvalidId,
                       std::string(kind_name(field.kind)) +
                           " is forbidden in this map type");
        }

        const std::uint32_t field_size =
            field.size == 0u ? default_size(field.kind, config) : field.size;

        const std::uint64_t begin = field.offset;
        std::uint64_t end = 0;
        if (add_overflow_u64(begin, field_size, end) ||
            end > static_cast<std::uint64_t>(map.value_size)) {
            result.add(ErrorCode::SPECIAL_FIELD_OUT_OF_BOUNDS, map.id,
                       kInvalidId,
                       std::string(kind_name(field.kind)) +
                           " interval exceeds value_size");
            continue;
        }

        const std::uint32_t alignment = required_alignment(field.kind);
        if ((field.offset % alignment) != 0u) {
            result.add(ErrorCode::SPECIAL_FIELD_MISALIGNED, map.id,
                       kInvalidId,
                       std::string(kind_name(field.kind)) +
                           " offset violates its alignment requirement");
        }

        resolved.push_back(ResolvedField{field.kind, begin, end});
    }

    for (std::size_t i = 0; i < resolved.size(); ++i) {
        for (std::size_t j = i + 1; j < resolved.size(); ++j) {
            if (ranges_overlap(resolved[i].begin, resolved[i].end,
                               resolved[j].begin, resolved[j].end)) {
                result.add(ErrorCode::SPECIAL_FIELDS_OVERLAP, map.id,
                           kInvalidId,
                           std::string(kind_name(resolved[i].kind)) +
                               " overlaps " + kind_name(resolved[j].kind));
            }
        }
    }

    return result;
}

ValidationResult validate_access_impl(const MapDefinition& map,
                                      const ValueLayout& layout,
                                      const MapAccessIntent& access) {
    ValidationResult result;

    if (access.map_id != map.id) {
        result.add(ErrorCode::UNKNOWN_MAP_ID, access.map_id,
                   access.program_id, "access targets a different map");
        return result;
    }

    if (access.type == AccessType::WRITE &&
        (map.map_flags & BPF_F_RDONLY_PROG) != 0u) {
        result.add(ErrorCode::READONLY_MAP_WRITE, map.id, access.program_id,
                   "write access conflicts with BPF_F_RDONLY_PROG");
    }

    if (access.size == 0u) {
        result.add(ErrorCode::ACCESS_ZERO_SIZE, map.id, access.program_id,
                   "access interval must have a non-zero size");
        return result;
    }

    const std::uint64_t begin = access.offset;
    std::uint64_t end = 0;
    if (add_overflow_u64(begin, access.size, end) ||
        end > static_cast<std::uint64_t>(map.value_size)) {
        result.add(ErrorCode::ACCESS_OUT_OF_BOUNDS, map.id,
                   access.program_id,
                   "access interval [offset, offset + size) is outside "
                   "value_size");
        return result;
    }

    for (const SpecialField& field : layout.fields) {
        const std::uint64_t field_begin = field.offset;
        const std::uint64_t field_end =
            field_begin + static_cast<std::uint64_t>(field.size);
        if (ranges_overlap(begin, end, field_begin, field_end)) {
            result.add(ErrorCode::ACCESS_OVERLAPS_SPECIAL_FIELD, map.id,
                       access.program_id,
                       std::string(kind_name(field.kind)) +
                           " raw bytes must not be read or written by "
                           "programs");
        }
    }

    return result;
}

}  // namespace ebpf_verify
