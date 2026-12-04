#include "zx/vmar.hpp"

namespace zx {

zx_status_t Vmo::create(Job* job, uint64_t size, uint32_t flags, Vmo* out) {
    if (out == nullptr || size == 0) {
        return ZX_ERR_INVALID_ARGS;
    }
    const bool want_exec = (flags & ZX_VMO_FLAG_EXEC) != 0u;
    if (want_exec && job != nullptr) {
        switch (job->effective_action(ZX_POL_NEW_VMO)) {
        case ZX_POL_ACTION_ALLOW:
        case ZX_POL_ACTION_ALLOW_EXCEPTION:
            break;
        case ZX_POL_ACTION_KILL:
            job->kill();
            return ZX_ERR_ACCESS_DENIED;
        default: // DENY / DENY_EXCEPTION
            return ZX_ERR_ACCESS_DENIED;
        }
    }
    out->size_ = size;
    out->executable_ = want_exec;
    return ZX_OK;
}

zx_status_t Vmo::replace_as_executable(Job* job) {
    if (executable_) {
        return ZX_OK; // already executable, nothing to do
    }
    if (job != nullptr) {
        switch (job->effective_action(ZX_POL_AMBIENT_MARK_VMO_EXEC)) {
        case ZX_POL_ACTION_ALLOW:
        case ZX_POL_ACTION_ALLOW_EXCEPTION:
            break;
        case ZX_POL_ACTION_KILL:
            job->kill();
            return ZX_ERR_ACCESS_DENIED;
        default: // DENY / DENY_EXCEPTION
            return ZX_ERR_ACCESS_DENIED;
        }
    }
    executable_ = true;
    return ZX_OK;
}

zx_status_t Vmar::map(const Vmo& vmo, uint32_t perm_flags) {
    const bool write = (perm_flags & ZX_VM_PERM_WRITE) != 0u;
    const bool exec = (perm_flags & ZX_VM_PERM_EXECUTE) != 0u;

    // Executable mappings require an executable VMO.
    if (exec && !vmo.executable()) {
        return ZX_ERR_ACCESS_DENIED;
    }

    // W^X: writable + executable mappings are subject to ZX_POL_VMAR_WX.
    if (write && exec && job_ != nullptr) {
        switch (job_->effective_action(ZX_POL_VMAR_WX)) {
        case ZX_POL_ACTION_ALLOW:
        case ZX_POL_ACTION_ALLOW_EXCEPTION:
            break;
        case ZX_POL_ACTION_KILL:
            job_->kill();
            return ZX_ERR_ACCESS_DENIED;
        default: // DENY / DENY_EXCEPTION
            return ZX_ERR_ACCESS_DENIED;
        }
    }

    mappings_.push_back(Mapping{perm_flags, vmo.size()});
    return ZX_OK;
}

} // namespace zx
