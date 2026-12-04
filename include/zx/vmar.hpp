#pragma once

#include <cstdint>
#include <vector>

#include "zx/policy.hpp"
#include "zx/status.hpp"

namespace zx {

// Mapping permission flags (subset of zx_vm_option_t).
enum zx_vm_perm_t : uint32_t {
    ZX_VM_PERM_READ = 1u << 0,
    ZX_VM_PERM_WRITE = 1u << 1,
    ZX_VM_PERM_EXECUTE = 1u << 2,
};

// VMO creation flags.
enum zx_vmo_flag_t : uint32_t {
    ZX_VMO_FLAG_NONE = 0u,
    ZX_VMO_FLAG_EXEC = 1u << 0, // request an executable VMO
};

// A virtual memory object. Executability is gated by job policy:
//  - creating an executable VMO consults ZX_POL_NEW_VMO;
//  - marking an existing VMO executable (zx_vmo_replace_as_executable)
//    consults ZX_POL_AMBIENT_MARK_VMO_EXEC.
class Vmo {
public:
    // Creates a VMO of `size` bytes. If flags contain ZX_VMO_FLAG_EXEC, the
    // job's effective ZX_POL_NEW_VMO policy must allow it.
    static zx_status_t create(Job* job, uint64_t size, uint32_t flags, Vmo* out);

    // Models zx_vmo_replace_as_executable: requires the ambient
    // ZX_POL_AMBIENT_MARK_VMO_EXEC policy to allow the transition.
    zx_status_t replace_as_executable(Job* job);

    uint64_t size() const { return size_; }
    bool executable() const { return executable_; }

private:
    uint64_t size_ = 0;
    bool executable_ = false;
};

// A virtual memory address region. Enforces W^X when mapping VMOs:
//  - a mapping requesting both ZX_VM_PERM_WRITE and ZX_VM_PERM_EXECUTE
//    consults the job's effective ZX_POL_VMAR_WX policy (ALLOW maps,
//    DENY fails with ZX_ERR_ACCESS_DENIED, KILL kills the job and fails);
//  - any executable mapping requires an executable VMO.
class Vmar {
public:
    explicit Vmar(Job* job) : job_(job) {}

    zx_status_t map(const Vmo& vmo, uint32_t perm_flags);

    Job* job() const { return job_; }
    size_t mapping_count() const { return mappings_.size(); }

private:
    struct Mapping {
        uint32_t perms;
        uint64_t size;
    };

    Job* job_;
    std::vector<Mapping> mappings_;
};

} // namespace zx
