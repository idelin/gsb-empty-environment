#include "gsb/acl.hpp"

#include "gsb/route.hpp"

namespace gsb {

Status PrebootAcl::add(RouteString route, const Uuid& uuid) {
    Error route_error = Error::Ok;
    if (!route::isValid(route, &route_error)) {
        return Status::failure(route_error);
    }
    AclEntry entry{route, uuid};
    for (const AclEntry& existing : entries_) {
        if (existing == entry) return Status::success(); // idempotent
    }
    if (entries_.size() >= kCapacity) {
        return Status::failure(Error::AclFull);
    }
    entries_.push_back(entry);
    return Status::success();
}

bool PrebootAcl::contains(RouteString route, const Uuid& uuid) const {
    AclEntry target{route, uuid};
    for (const AclEntry& entry : entries_) {
        if (entry == target) return true;
    }
    return false;
}

} // namespace gsb
