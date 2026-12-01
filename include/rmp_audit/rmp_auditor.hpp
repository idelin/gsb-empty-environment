#pragma once

#include "rmp_entry.hpp"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace rmp_audit {

// Composite key for the (ASID, GPA) -> PFN direction of the invariant map.
struct GpaKey {
    std::uint32_t asid = 0;
    std::uint64_t gpa = 0;

    bool operator==(const GpaKey& other) const noexcept {
        return asid == other.asid && gpa == other.gpa;
    }
};

struct GpaKeyHash {
    std::size_t operator()(const GpaKey& key) const noexcept;
};

// RMPUPDATE operation kind issued by the Hypervisor.
enum class RmpUpdateOp : std::uint8_t {
    Assign = 0,  // Allocate / program an RMP entry for a guest page.
    Reclaim = 1,  // Reclaim / clear an assigned RMP entry.
};

// Request for the RMPUPDATE audit gate. `entry` carries the proposed full
// entry; `entry.pfn` is ignored in favour of `pfn` (the table index).
// `guest_revoke_notified` is set by the VMM event layer when it holds proof
// that the guest completed revocation of a validated page (PVALIDATE
// invalidate or the guest page-remap handshake).
struct RmpUpdateRequest {
    RmpUpdateOp op = RmpUpdateOp::Assign;
    std::uint64_t pfn = 0;
    RmpEntry entry{};
    bool guest_revoke_notified = false;
};

// Request for the PVALIDATE audit gate, issued by the Guest (mediated by the
// VMM integration). `validate == true` sets Validated; false revokes it.
struct PvalidateRequest {
    std::uint32_t asid = 0;
    std::uint64_t gpa = 0;
    bool validate = true;
};

// Request for the RMPADJUST audit gate. The requester VMPL comes from the
// guest VMSA/calling context; `target_vmpl` selects the permission nibble to
// tighten and `new_perm` is the proposed 4-bit mask.
struct RmpAdjustRequest {
    std::uint32_t asid = 0;
    std::uint64_t gpa = 0;
    std::uint8_t requester_vmpl = 0;  // 0 = highest privilege .. 3 = lowest
    std::uint8_t target_vmpl = 0;
    std::uint8_t new_perm = 0;
};

// Stateful audit core. It owns the shadow RMP (decoded entries plus the two
// directional maps) and exposes gate methods that validate a proposed command
// against every structural and invariant rule. A gate commits the transition
// to the shadow state only when the verdict is Ok; the VMM must submit the
// real RMPUPDATE / PVALIDATE / RMPADJUST to hardware only after Ok.
class RmpAuditor {
public:
    RmpAuditor() = default;

    // Batch-audit a contiguous RMP image: slot i is the 16-byte entry for
    // PFN i. On success the shadow state is replaced by the image; on failure
    // the previous shadow state is preserved.
    AuditResult load_rmp_image(const std::uint8_t* image,
                                std::size_t byte_length);
    AuditResult load_rmp_image(const std::vector<std::uint8_t>& image);

    // Command gateways (validate then commit the shadow transition).
    AuditResult rmp_update(const RmpUpdateRequest& request);
    AuditResult pvalidate(const PvalidateRequest& request);
    AuditResult rmp_adjust(const RmpAdjustRequest& request);

    // Introspection helpers for VMM logging / policy integration.
    const RmpEntry* entry_at_pfn(std::uint64_t pfn) const;
    const RmpEntry* entry_at_gpa(std::uint32_t asid, std::uint64_t gpa) const;
    std::uint32_t owner_asid_at_pfn(std::uint64_t pfn) const;
    std::size_t assigned_entry_count() const noexcept;
    std::size_t covered_frame_count() const noexcept;
    void clear() noexcept;

private:
    using EntryMap = std::unordered_map<std::uint64_t, RmpEntry>;
    using OwnerMap = std::unordered_map<std::uint64_t, std::uint32_t>;
    using BaseMap = std::unordered_map<std::uint64_t, std::uint64_t>;
    using GpaMap = std::unordered_map<GpaKey, std::uint64_t, GpaKeyHash>;

    EntryMap entries_;    // entry base PFN -> logical entry (2 MiB record at aligned base)
    OwnerMap frame_owner_;  // every covered 4 KiB frame -> owning ASID
    BaseMap frame_base_;  // every covered 4 KiB frame -> entry base PFN
    GpaMap gpa_to_pfn_;  // (ASID, GPA) -> entry base PFN

    const RmpEntry* find_covering(std::uint64_t pfn) const;
    AuditResult check_placement(const RmpEntry& candidate) const;
    void install_entry(const RmpEntry& entry);
    void erase_entry(const RmpEntry& entry);
};

}  // namespace rmp_audit
