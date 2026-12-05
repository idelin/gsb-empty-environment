#pragma once

#include "gsb/types.hpp"

#include <cstddef>
#include <vector>

namespace gsb {

// One Pre-boot ACL entry: the exact (RouteString, 128-bit UUID) identity of
// a peripheral allowed by firmware during the pre-boot / resume window.
struct AclEntry {
    RouteString route = 0;
    Uuid uuid{};

    bool operator==(const AclEntry& other) const {
        return route == other.route && uuid == other.uuid;
    }
};

// Fixed-capacity (16 entries) Pre-boot whitelist.
class PrebootAcl {
public:
    static constexpr std::size_t kCapacity = 16;

    // Adds an entry. Duplicate pairs are accepted idempotently; adding beyond
    // capacity returns Error::AclFull.
    Status add(RouteString route, const Uuid& uuid);

    bool contains(RouteString route, const Uuid& uuid) const;

    std::size_t size() const { return entries_.size(); }
    void clear() { entries_.clear(); }
    const std::vector<AclEntry>& entries() const { return entries_; }

private:
    std::vector<AclEntry> entries_;
};

} // namespace gsb
