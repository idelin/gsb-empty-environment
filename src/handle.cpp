#include "zx/handle.hpp"

namespace zx {

zx_handle_t HandleTable::add(std::shared_ptr<KernelObject> obj, zx_rights_t rights) {
    if (!obj || rights == ZX_RIGHT_NONE) {
        return ZX_HANDLE_INVALID;
    }
    const zx_handle_t h = next_handle_++;
    entries_.emplace(h, Entry{std::move(obj), rights});
    return h;
}

zx_status_t HandleTable::close(zx_handle_t handle) {
    return entries_.erase(handle) != 0 ? ZX_OK : ZX_ERR_BAD_HANDLE;
}

zx_status_t HandleTable::validate_derive(zx_handle_t handle,
                                         zx_rights_t required_right,
                                         zx_rights_t target_rights,
                                         Entry* out) const {
    auto it = entries_.find(handle);
    if (it == entries_.end()) {
        return ZX_ERR_BAD_HANDLE;
    }
    const Entry& src = it->second;
    if ((src.rights & required_right) == 0u) {
        return ZX_ERR_ACCESS_DENIED;
    }
    // Rights may only attenuate: the derived handle must not gain rights the
    // source does not possess.
    if (!rights_is_subset(target_rights, src.rights)) {
        return ZX_ERR_ACCESS_DENIED;
    }
    if (target_rights == ZX_RIGHT_NONE) {
        return ZX_ERR_INVALID_ARGS;
    }
    *out = src;
    return ZX_OK;
}

zx_status_t HandleTable::duplicate(zx_handle_t handle, zx_rights_t target_rights,
                                   zx_handle_t* out) {
    if (out == nullptr) {
        return ZX_ERR_INVALID_ARGS;
    }
    Entry derived;
    zx_status_t st =
        validate_derive(handle, ZX_RIGHT_DUPLICATE, target_rights, &derived);
    if (st != ZX_OK) {
        return st;
    }
    *out = add(derived.obj, target_rights);
    return ZX_OK;
}

zx_status_t HandleTable::transfer(zx_handle_t handle, HandleTable& peer,
                                  zx_rights_t target_rights, zx_handle_t* out) {
    if (out == nullptr) {
        return ZX_ERR_INVALID_ARGS;
    }
    Entry derived;
    zx_status_t st =
        validate_derive(handle, ZX_RIGHT_TRANSFER, target_rights, &derived);
    if (st != ZX_OK) {
        return st;
    }
    const zx_handle_t dest = peer.add(derived.obj, target_rights);
    if (dest == ZX_HANDLE_INVALID) {
        return ZX_ERR_INTERNAL;
    }
    // Channel-write semantics: the source handle is consumed on success.
    entries_.erase(handle);
    *out = dest;
    return ZX_OK;
}

bool HandleTable::is_valid(zx_handle_t handle) const {
    return entries_.find(handle) != entries_.end();
}

zx_rights_t HandleTable::rights_of(zx_handle_t handle) const {
    auto it = entries_.find(handle);
    return it == entries_.end() ? ZX_RIGHT_NONE : it->second.rights;
}

zx_obj_type_t HandleTable::type_of(zx_handle_t handle) const {
    auto it = entries_.find(handle);
    return it == entries_.end() ? ZX_OBJ_TYPE_NONE : it->second.obj->type;
}

std::shared_ptr<KernelObject> HandleTable::object_of(zx_handle_t handle) const {
    auto it = entries_.find(handle);
    return it == entries_.end() ? nullptr : it->second.obj;
}

} // namespace zx
