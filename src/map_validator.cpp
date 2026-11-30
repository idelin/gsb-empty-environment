#include "ebpf_verify/verifier.hpp"

#include <string>

namespace ebpf_verify {

namespace {

constexpr std::uint32_t kKnownFlags =
    BPF_F_NO_PREALLOC | BPF_F_NO_COMMON_LRU | BPF_F_NUMA_NODE |
    BPF_F_RDONLY_PROG | BPF_F_WRONLY_PROG | BPF_F_STACK_BUILD_ID |
    BPF_F_ZERO_SEED | BPF_F_LOCK | BPF_F_MMAPABLE | BPF_F_PRESERVE_ELEMS |
    BPF_F_INNER_MAP;

bool is_percpu(MapType type) noexcept {
    return type == MapType::PERCPU_HASH || type == MapType::PERCPU_ARRAY;
}

bool supports_no_prealloc(MapType type) noexcept {
    return type == MapType::HASH || type == MapType::PERCPU_HASH;
}

std::uint32_t allowed_flags(MapType type) noexcept {
    switch (type) {
        case MapType::HASH:
        case MapType::PERCPU_HASH:
            return BPF_F_NO_PREALLOC | BPF_F_RDONLY_PROG |
                   BPF_F_WRONLY_PROG | BPF_F_ZERO_SEED | BPF_F_NUMA_NODE |
                   BPF_F_LOCK;
        case MapType::ARRAY:
        case MapType::PERCPU_ARRAY:
            return BPF_F_RDONLY_PROG | BPF_F_WRONLY_PROG | BPF_F_NUMA_NODE |
                   BPF_F_LOCK;
        case MapType::PROG_ARRAY:
            return 0u;
        case MapType::RINGBUF:
            return BPF_F_NUMA_NODE;
    }
    return 0u;
}

std::string hex(std::uint32_t value) {
    static const char digits[] = "0123456789abcdef";
    std::string text = "0x";
    bool started = false;
    for (int shift = 28; shift >= 0; shift -= 4) {
        int nibble = static_cast<int>((value >> static_cast<unsigned>(shift)) &
                                      0xFu);
        if (nibble != 0 || started || shift == 0) {
            text.push_back(digits[nibble]);
            started = true;
        }
    }
    return text;
}

void validate_ringbuf(const MapDefinition& map, ValidationResult& result) {
    if (map.key_size != 0u || map.value_size != 0u) {
        result.add(ErrorCode::RINGBUF_INVALID_SIZES, map.id, kInvalidId,
                   "RINGBUF requires key_size == 0 and value_size == 0");
    }
    if (!is_power_of_two_u64(map.max_entries)) {
        result.add(ErrorCode::RINGBUF_NON_POWER_OF_TWO, map.id, kInvalidId,
                   "RINGBUF max_entries must be a power of two");
    }
    if (map.max_entries < kPageSize ||
        (map.max_entries % kPageSize) != 0u) {
        result.add(ErrorCode::RINGBUF_NOT_PAGE_ALIGNED, map.id, kInvalidId,
                   "RINGBUF max_entries must be at least one 4 KiB page and "
                   "page aligned");
    }
}

void validate_type_sizes(const MapDefinition& map, ValidationResult& result) {
    switch (map.type) {
        case MapType::ARRAY:
        case MapType::PROG_ARRAY:
        case MapType::PERCPU_ARRAY:
            if (map.key_size != 4u) {
                result.add(ErrorCode::INVALID_KEY_SIZE, map.id, kInvalidId,
                           "array-style map requires key_size == 4");
            }
            break;
        case MapType::HASH:
        case MapType::PERCPU_HASH:
            if (map.key_size == 0u) {
                result.add(ErrorCode::INVALID_KEY_SIZE, map.id, kInvalidId,
                           "hash map requires a non-zero key_size");
            }
            break;
        case MapType::RINGBUF:
            break;
    }

    if (map.type == MapType::PROG_ARRAY && map.value_size != 4u) {
        result.add(ErrorCode::INVALID_VALUE_SIZE, map.id, kInvalidId,
                   "PROG_ARRAY requires value_size == 4 (program fd)");
    }
    if (map.type != MapType::RINGBUF && map.value_size == 0u) {
        result.add(ErrorCode::INVALID_VALUE_SIZE, map.id, kInvalidId,
                   "map requires a non-zero value_size");
    }
}

void validate_flags(const MapDefinition& map, bool program_requests_write,
                    ValidationResult& result) {
    const std::uint32_t reserved = map.map_flags & ~kKnownFlags;
    if (reserved != 0u) {
        result.add(ErrorCode::RESERVED_FLAG_SET, map.id, kInvalidId,
                   "reserved/unknown map_flags bits are set: " +
                       hex(reserved));
    }

    const std::uint32_t forbidden =
        map.map_flags & ~allowed_flags(map.type) & kKnownFlags;
    if (forbidden != 0u) {
        result.add(ErrorCode::FORBIDDEN_FLAG_FOR_TYPE, map.id, kInvalidId,
                   "flags are not permitted for this map type: " +
                       hex(forbidden));
    }

    if ((map.map_flags & BPF_F_RDONLY_PROG) != 0u &&
        (map.map_flags & BPF_F_WRONLY_PROG) != 0u) {
        result.add(ErrorCode::MUTUALLY_EXCLUSIVE_FLAGS, map.id, kInvalidId,
                   "BPF_F_RDONLY_PROG and BPF_F_WRONLY_PROG are mutually "
                   "exclusive");
    }

    if ((map.map_flags & BPF_F_NO_PREALLOC) != 0u &&
        !supports_no_prealloc(map.type)) {
        result.add(ErrorCode::FORBIDDEN_FLAG_FOR_TYPE, map.id, kInvalidId,
                   "BPF_F_NO_PREALLOC conflicts with a preallocated map "
                   "type");
    }

    if (program_requests_write &&
        (map.map_flags & BPF_F_RDONLY_PROG) != 0u) {
        result.add(ErrorCode::READONLY_MAP_WRITE, map.id, kInvalidId,
                   "BPF_F_RDONLY_PROG map cannot be written by a BPF "
                   "program");
    }
}

void validate_memory(const MapDefinition& map, const ValidationConfig& config,
                     ValidationResult& result) {
    if (map.type == MapType::RINGBUF) {
        if (static_cast<std::uint64_t>(map.max_entries) >
            config.total_memory_quota) {
            result.add(ErrorCode::MEMORY_QUOTA_EXCEEDED, map.id, kInvalidId,
                       "RINGBUF byte allocation exceeds the total memory "
                       "quota");
        }
        return;
    }

    std::uint64_t element_bytes = 0;
    if (mul_overflow_u64(map.value_size, map.max_entries, element_bytes)) {
        result.add(ErrorCode::MULTIPLY_OVERFLOW, map.id, kInvalidId,
                   "value_size * max_entries overflows uint64");
        return;
    }

    if (is_percpu(map.type)) {
        std::uint64_t single_value = 0;
        if (mul_overflow_u64(map.value_size, config.num_possible_cpus,
                             single_value)) {
            result.add(ErrorCode::MULTIPLY_OVERFLOW, map.id, kInvalidId,
                       "per-cpu value_size * num_possible_cpus overflows "
                       "uint64");
            return;
        }
        if (single_value > config.percpu_value_quota) {
            result.add(ErrorCode::MEMORY_QUOTA_EXCEEDED, map.id, kInvalidId,
                       "per-cpu single-value allocation exceeds its quota");
        }

        std::uint64_t total_bytes = 0;
        if (mul_overflow_u64(single_value, map.max_entries, total_bytes)) {
            result.add(ErrorCode::MULTIPLY_OVERFLOW, map.id, kInvalidId,
                       "per-cpu total quota multiplication overflows uint64");
            return;
        }
        if (total_bytes > config.total_memory_quota) {
            result.add(ErrorCode::MEMORY_QUOTA_EXCEEDED, map.id, kInvalidId,
                       "per-cpu total allocation exceeds the total memory "
                       "quota");
        }
        return;
    }

    if (element_bytes > config.total_memory_quota) {
        result.add(ErrorCode::MEMORY_QUOTA_EXCEEDED, map.id, kInvalidId,
                   "map value allocation exceeds the total memory quota");
    }
}

}  // namespace

ValidationResult validate_map_impl(const MapDefinition& map,
                                   const ValidationConfig& config,
                                   bool program_requests_write) {
    ValidationResult result;

    if (map.max_entries == 0u) {
        result.add(ErrorCode::ZERO_MAX_ENTRIES, map.id, kInvalidId,
                   "max_entries must be non-zero");
    }

    validate_flags(map, program_requests_write, result);

    if (map.type == MapType::RINGBUF) {
        validate_ringbuf(map, result);
    } else {
        validate_type_sizes(map, result);
    }

    validate_memory(map, config, result);
    return result;
}

}  // namespace ebpf_verify
