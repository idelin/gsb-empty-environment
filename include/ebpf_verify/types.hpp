#ifndef EBPF_VERIFY_TYPES_HPP
#define EBPF_VERIFY_TYPES_HPP

#include <cstdint>
#include <vector>

namespace ebpf_verify {

constexpr std::uint32_t kInvalidId = UINT32_MAX;
constexpr std::uint32_t kPageSize = 4096u;
constexpr std::uint32_t kMaxTailCalls = 33u;

enum class MapType : std::uint8_t {
    HASH = 1,
    ARRAY = 2,
    PROG_ARRAY = 3,
    PERCPU_HASH = 5,
    PERCPU_ARRAY = 6,
    RINGBUF = 27,
};

enum MapFlags : std::uint32_t {
    BPF_F_NO_PREALLOC = 1u << 0,
    BPF_F_NO_COMMON_LRU = 1u << 1,
    BPF_F_NUMA_NODE = 1u << 2,
    BPF_F_RDONLY = 1u << 3,
    BPF_F_WRONLY = 1u << 4,
    BPF_F_STACK_BUILD_ID = 1u << 5,
    BPF_F_ZERO_SEED = 1u << 6,
    BPF_F_LOCK = 1u << 7,
    BPF_F_RDONLY_PROG = 1u << 3,
    BPF_F_WRONLY_PROG = 1u << 4,
    BPF_F_MMAPABLE = 1u << 10,
    BPF_F_PRESERVE_ELEMS = 1u << 11,
    BPF_F_INNER_MAP = 1u << 12,
};

enum class SpecialKind : std::uint8_t {
    SPIN_LOCK = 1,
    TIMER = 2,
    KPTR = 3,
};

enum class AccessType : std::uint8_t {
    READ = 1,
    WRITE = 2,
};

struct MapDefinition {
    std::uint32_t id = kInvalidId;
    std::uint32_t owner_tenant = 0;
    MapType type = MapType::HASH;
    std::uint32_t key_size = 0;
    std::uint32_t value_size = 0;
    std::uint32_t max_entries = 0;
    std::uint32_t map_flags = 0;
};

struct SpecialField {
    SpecialKind kind = SpecialKind::KPTR;
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
};

struct ValueLayout {
    std::uint32_t map_id = kInvalidId;
    std::uint32_t value_size = 0;
    std::vector<SpecialField> fields;
};

struct MapAccessIntent {
    std::uint32_t program_id = kInvalidId;
    std::uint32_t map_id = kInvalidId;
    AccessType type = AccessType::READ;
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
};

struct ProgramInfo {
    std::uint32_t id = kInvalidId;
    std::uint32_t tenant = 0;
    std::uint32_t privilege_level = 0;
};

struct TailCallEdge {
    std::uint32_t caller_program_id = kInvalidId;
    std::uint32_t prog_array_map_id = kInvalidId;
    std::uint32_t index = 0;
    std::uint32_t callee_program_id = kInvalidId;
};

struct ValidationConfig {
    std::uint32_t num_possible_cpus = 128u;
    std::uint64_t total_memory_quota = UINT64_MAX;
    std::uint64_t percpu_value_quota = UINT64_MAX;
    std::uint32_t spin_lock_size = 4u;
    std::uint32_t timer_size = 104u;
    std::uint32_t kptr_size = 8u;
};

}  // namespace ebpf_verify

#endif  // EBPF_VERIFY_TYPES_HPP
