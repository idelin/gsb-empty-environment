#pragma once

#include <cstdint>
#include <memory>
#include <unordered_map>

#include "zx/rights.hpp"
#include "zx/status.hpp"

namespace zx {

using zx_handle_t = uint32_t;
constexpr zx_handle_t ZX_HANDLE_INVALID = 0u;

// Mirrors zx_obj_type_t for the object kinds this model tracks.
enum zx_obj_type_t : uint32_t {
    ZX_OBJ_TYPE_NONE = 0,
    ZX_OBJ_TYPE_PROCESS = 1,
    ZX_OBJ_TYPE_THREAD = 2,
    ZX_OBJ_TYPE_VMO = 3,
    ZX_OBJ_TYPE_CHANNEL = 4,
    ZX_OBJ_TYPE_EVENT = 5,
    ZX_OBJ_TYPE_JOB = 9,
    ZX_OBJ_TYPE_VMAR = 12,
};

// A kernel object referenced by handles. Real objects carry state; here the
// type tag is sufficient for rights/policy modeling.
struct KernelObject {
    explicit KernelObject(zx_obj_type_t t) : type(t) {}
    zx_obj_type_t type;
};

// Per-process handle table. Enforces Zircon's rights attenuation rules:
//  - duplicate requires ZX_RIGHT_DUPLICATE on the source handle;
//  - transfer requires ZX_RIGHT_TRANSFER on the source handle;
//  - in both cases the requested rights must be a subset of the source
//    handle's rights (no privilege escalation).
class HandleTable {
public:
    HandleTable() = default;
    HandleTable(const HandleTable&) = delete;
    HandleTable& operator=(const HandleTable&) = delete;

    // Installs a handle for `obj` with the given rights. Returns the handle
    // value, or ZX_HANDLE_INVALID if the rights mask is empty.
    zx_handle_t add(std::shared_ptr<KernelObject> obj, zx_rights_t rights);

    // Closes `handle`; ZX_ERR_BAD_HANDLE if unknown.
    zx_status_t close(zx_handle_t handle);

    // Models zx_handle_duplicate: validates ZX_RIGHT_DUPLICATE and that
    // `target_rights` is a subset of the source rights, then installs a new
    // handle to the same object in this table.
    zx_status_t duplicate(zx_handle_t handle, zx_rights_t target_rights,
                          zx_handle_t* out);

    // Models sending a handle across a channel: validates ZX_RIGHT_TRANSFER
    // and rights subset, installs the handle in `peer`, and consumes the
    // source handle (channel-write semantics).
    zx_status_t transfer(zx_handle_t handle, HandleTable& peer,
                         zx_rights_t target_rights, zx_handle_t* out);

    bool is_valid(zx_handle_t handle) const;
    zx_rights_t rights_of(zx_handle_t handle) const; // ZX_RIGHT_NONE if invalid
    zx_obj_type_t type_of(zx_handle_t handle) const; // ZX_OBJ_TYPE_NONE if invalid
    std::shared_ptr<KernelObject> object_of(zx_handle_t handle) const;
    size_t size() const { return entries_.size(); }

private:
    struct Entry {
        std::shared_ptr<KernelObject> obj;
        zx_rights_t rights;
    };

    zx_status_t validate_derive(zx_handle_t handle, zx_rights_t required_right,
                                zx_rights_t target_rights, Entry* out) const;

    std::unordered_map<zx_handle_t, Entry> entries_;
    zx_handle_t next_handle_ = 1; // 0 is ZX_HANDLE_INVALID
};

} // namespace zx
