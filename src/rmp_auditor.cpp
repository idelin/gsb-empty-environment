#include "rmp_audit/rmp_auditor.hpp"

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace rmp_audit {

namespace {

std::string format_hex(std::uint64_t value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%llx",
                  static_cast<unsigned long long>(value));
    return std::string(buffer);
}

}  // namespace

std::size_t GpaKeyHash::operator()(const GpaKey& key) const noexcept {
    // SplitMix64-style mixing over (ASID, GPA) so adversarial GPA values
    // cannot force pathological bucket clustering.
    std::uint64_t hash = key.gpa;
    hash ^= static_cast<std::uint64_t>(key.asid) +
            0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
    hash ^= hash >> 30;
    hash *= 0xbf58476d1ce4e5b9ULL;
    hash ^= hash >> 27;
    hash *= 0x94d049bb133111ebULL;
    hash ^= hash >> 31;
    return static_cast<std::size_t>(hash);
}

AuditResult RmpAuditor::load_rmp_image(const std::vector<std::uint8_t>& image) {
    return load_rmp_image(image.data(), image.size());
}

AuditResult RmpAuditor::load_rmp_image(const std::uint8_t* image,
                                       std::size_t byte_length) {
    if (image == nullptr) {
        if (byte_length == 0) {
            clear();
            return AuditResult::success("empty RMP image loaded");
        }
        return AuditResult::failure(RmpStatus::InvalidCommand,
                                    "null RMP image with non-zero length");
    }
    if ((byte_length % kRmpEntryWireSize) != 0) {
        return AuditResult::failure(
            RmpStatus::InvalidImageLength,
            "RMP image length must be a multiple of 16 bytes");
    }

    const std::size_t entry_count = byte_length / kRmpEntryWireSize;
    std::vector<RmpEntry> parsed;
    parsed.reserve(entry_count);

    for (std::size_t index = 0; index < entry_count; ++index) {
        const std::uint8_t* slot = image + index * kRmpEntryWireSize;
        RmpEntry entry;
        AuditResult decoded = decode_rmp_entry(
            slot, kRmpEntryWireSize, static_cast<std::uint64_t>(index), entry);
        if (!decoded.ok()) {
            return AuditResult::failure(
                decoded.code,
                "RMP slot PFN " + std::to_string(index) + ": " + decoded.detail);
        }
        parsed.push_back(entry);
    }

    // Build the candidate shadow state first; only swap it in once every
    // cross-entry invariant has been verified, so a rejected image leaves the
    // previously committed state untouched.
    RmpAuditor candidate;
    for (const RmpEntry& entry : parsed) {
        if (!entry.assigned) {
            continue;
        }
        AuditResult placement = candidate.check_placement(entry);
        if (!placement.ok()) {
            return AuditResult::failure(
                placement.code,
                "RMP slot PFN " + std::to_string(entry.pfn) + ": " +
                    placement.detail);
        }
        candidate.install_entry(entry);
    }

    *this = std::move(candidate);
    return AuditResult::success(
        "RMP image audited: " + std::to_string(assigned_entry_count()) +
        " assigned entries");
}

const RmpEntry* RmpAuditor::find_covering(std::uint64_t pfn) const {
    auto base_it = frame_base_.find(pfn);
    if (base_it == frame_base_.end()) {
        return nullptr;
    }
    auto entry_it = entries_.find(base_it->second);
    if (entry_it == entries_.end()) {
        return nullptr;
    }
    return &entry_it->second;
}

AuditResult RmpAuditor::check_placement(const RmpEntry& candidate) const {
    const std::uint64_t frame_count =
        (candidate.page_size == PageSizeKind::Page2M) ? k4kFramesPer2m : 1ULL;

    for (std::uint64_t offset = 0; offset < frame_count; ++offset) {
        const std::uint64_t frame = candidate.pfn + offset;
        auto owner_it = frame_owner_.find(frame);
        if (owner_it == frame_owner_.end()) {
            continue;
        }

        const std::uint32_t existing_asid = owner_it->second;
        const RmpEntry* existing = find_covering(frame);
        const bool existing_is_2m =
            (existing != nullptr &&
             existing->page_size == PageSizeKind::Page2M);
        const bool candidate_is_2m =
            (candidate.page_size == PageSizeKind::Page2M);

        // A 4 KiB sub-page carved out of a live 2 MiB allocation is the classic
        // huge-page aliasing / size-confusion attack. The 2 MiB assignment must
        // be revoked and reclaimed first.
        if (!candidate_is_2m && existing_is_2m) {
            return AuditResult::failure(
                RmpStatus::HugePageSubpageSplit,
                "4 KiB PFN " + std::to_string(frame) +
                    " is inside a live 2 MiB region (base PFN " +
                    std::to_string(existing->pfn) + "); revoke/reclaim the "
                    "2 MiB allocation before splitting its sub-pages");
        }

        // A new 2 MiB region must not swallow frames already assigned as 4 KiB.
        if (candidate_is_2m && !existing_is_2m) {
            return AuditResult::failure(
                RmpStatus::HugePageRegionOverlap,
                "2 MiB region at PFN " + std::to_string(candidate.pfn) +
                    " overlaps an existing 4 KiB assignment at PFN " +
                    std::to_string(frame));
        }

        // One host PFN (and therefore every frame of a huge region) may belong
        // to at most one live ASID.
        if (existing_asid != candidate.asid) {
            return AuditResult::failure(
                RmpStatus::PfnAliasedToOtherAsid,
                "PFN " + std::to_string(frame) +
                    " is already owned by ASID " +
                    std::to_string(existing_asid) +
                    " and cannot be assigned to ASID " +
                    std::to_string(candidate.asid));
        }

        return AuditResult::failure(
            RmpStatus::AssignmentSlotOccupied,
            "PFN " + std::to_string(frame) +
                " already has a live assignment; reclaim it before "
                "reprogramming");
    }

    // Directional invariant: (ASID, GPA) identifies at most one host PFN.
    const GpaKey gpa_key{candidate.asid, candidate.gpa};
    auto gpa_it = gpa_to_pfn_.find(gpa_key);
    if (gpa_it != gpa_to_pfn_.end() && gpa_it->second != candidate.pfn) {
        return AuditResult::failure(
            RmpStatus::GpaMappedToMultiplePfns,
            "(" + std::to_string(candidate.asid) + ", GPA " +
                format_hex(candidate.gpa) + ") already maps to PFN " +
                std::to_string(gpa_it->second) + "; refusing PFN " +
                std::to_string(candidate.pfn));
    }

    return AuditResult::success();
}

void RmpAuditor::install_entry(const RmpEntry& entry) {
    entries_[entry.pfn] = entry;

    const std::uint64_t frame_count =
        (entry.page_size == PageSizeKind::Page2M) ? k4kFramesPer2m : 1ULL;
    for (std::uint64_t offset = 0; offset < frame_count; ++offset) {
        const std::uint64_t frame = entry.pfn + offset;
        frame_owner_[frame] = entry.asid;
        frame_base_[frame] = entry.pfn;
    }

    gpa_to_pfn_[GpaKey{entry.asid, entry.gpa}] = entry.pfn;
}

void RmpAuditor::erase_entry(const RmpEntry& entry) {
    entries_.erase(entry.pfn);

    const std::uint64_t frame_count =
        (entry.page_size == PageSizeKind::Page2M) ? k4kFramesPer2m : 1ULL;
    for (std::uint64_t offset = 0; offset < frame_count; ++offset) {
        const std::uint64_t frame = entry.pfn + offset;
        frame_owner_.erase(frame);
        frame_base_.erase(frame);
    }

    gpa_to_pfn_.erase(GpaKey{entry.asid, entry.gpa});
}

AuditResult RmpAuditor::rmp_update(const RmpUpdateRequest& request) {
    if (request.op != RmpUpdateOp::Assign &&
        request.op != RmpUpdateOp::Reclaim) {
        return AuditResult::failure(RmpStatus::InvalidCommand,
                                    "unknown RMPUPDATE operation");
    }

    RmpEntry proposed = request.entry;
    proposed.pfn = request.pfn;

    AuditResult shape = validate_entry_shape(proposed);
    if (!shape.ok()) {
        return shape;
    }

    if (request.op == RmpUpdateOp::Assign) {
        if (!proposed.assigned) {
            return AuditResult::failure(
                RmpStatus::InvalidCommand,
                "RMPUPDATE Assign requires Assigned=1 in the proposed entry");
        }

        // The Hypervisor allocates and owns the assignment metadata but must
        // never assert the guest validation state: Validated is transitioned
        // only by the Guest PVALIDATE path.
        if (proposed.validated) {
            return AuditResult::failure(
                RmpStatus::HvSetValidatedBit,
                "Hypervisor RMPUPDATE must not set Validated=1; validation "
                "is performed exclusively by PVALIDATE");
        }

        // Command-state guards against the entry currently covering PFN.
        const RmpEntry* current = find_covering(request.pfn);
        if (current != nullptr) {
            if (current->immutable) {
                return AuditResult::failure(
                    RmpStatus::ImmutableWriteDenied,
                    "PFN " + std::to_string(request.pfn) +
                        " is an Immutable firmware/VMSA page; RMPUPDATE "
                        "overwrite is forbidden");
            }
            if (current->validated && !request.guest_revoke_notified) {
                return AuditResult::failure(
                    RmpStatus::ValidatedRemapWithoutRevoke,
                    "PFN " + std::to_string(request.pfn) +
                        " is Assigned and Validated; the Guest must revoke "
                        "(PVALIDATE invalidate) and the VMM must record the "
                        "notification before remapping");
            }
        }

        AuditResult placement = check_placement(proposed);
        if (!placement.ok()) {
            return placement;
        }

        install_entry(proposed);
        return AuditResult::success(
            "RMPUPDATE Assign accepted for PFN " +
            std::to_string(request.pfn));
    }

    // RMPUPDATE Reclaim: tear down the live assignment covering the PFN.
    const RmpEntry* current = find_covering(request.pfn);
    if (current == nullptr) {
        return AuditResult::failure(
            RmpStatus::RmpEntryNotFound,
            "RMPUPDATE Reclaim found no assigned entry at PFN " +
                std::to_string(request.pfn));
    }

    if (current->immutable) {
        return AuditResult::failure(
            RmpStatus::ImmutableWriteDenied,
            "Cannot reclaim Immutable firmware/VMSA page at PFN " +
                std::to_string(request.pfn));
    }

    if (current->validated && !request.guest_revoke_notified) {
        return AuditResult::failure(
            RmpStatus::ValidatedRemapWithoutRevoke,
            "PFN " + std::to_string(request.pfn) +
                " is still Validated; Guest revocation (PVALIDATE invalidate) "
                "is required before Hypervisor reclaim");
    }

    RmpEntry removed = *current;
    erase_entry(removed);
    return AuditResult::success(
        "RMPUPDATE Reclaim accepted for PFN " +
        std::to_string(removed.pfn));
}

AuditResult RmpAuditor::pvalidate(const PvalidateRequest& request) {
    if (request.asid == 0) {
        return AuditResult::failure(RmpStatus::InvalidAsid,
                                    "PVALIDATE requires a non-zero ASID");
    }

    const GpaKey key{request.asid, request.gpa};
    auto gpa_it = gpa_to_pfn_.find(key);
    if (gpa_it == gpa_to_pfn_.end()) {
        return AuditResult::failure(
            RmpStatus::RmpEntryNotFound,
            "PVALIDATE target (" + std::to_string(request.asid) + ", GPA " +
                format_hex(request.gpa) + ") has no assigned RMP entry");
    }

    auto entry_it = entries_.find(gpa_it->second);
    if (entry_it == entries_.end()) {
        return AuditResult::failure(RmpStatus::RmpEntryNotFound,
                                    "internal RMP map inconsistency");
    }
    RmpEntry& entry = entry_it->second;

    if (request.validate) {
        if (entry.validated) {
            return AuditResult::failure(
                RmpStatus::InvalidPvalidateTransition,
                "PVALIDATE validate on an already Validated page is not a "
                "valid state transition");
        }
        entry.validated = true;
        return AuditResult::success(
            "PVALIDATE validated (" + std::to_string(request.asid) + ", GPA " +
            format_hex(request.gpa) + ")");
    }

    if (!entry.validated) {
        return AuditResult::failure(
            RmpStatus::InvalidPvalidateTransition,
            "PVALIDATE invalidate on a non-Validated page is not a valid "
            "state transition");
    }
    entry.validated = false;
    return AuditResult::success(
        "PVALIDATE revoked validation for (" + std::to_string(request.asid) +
        ", GPA " + format_hex(request.gpa) + ")");
}

AuditResult RmpAuditor::rmp_adjust(const RmpAdjustRequest& request) {
    if (request.requester_vmpl >= kVmplCount ||
        request.target_vmpl >= kVmplCount) {
        return AuditResult::failure(
            RmpStatus::VmplIndexOutOfRange,
            "VMPL index must be in [0, 3]");
    }

    if ((static_cast<unsigned int>(request.new_perm) &
         ~static_cast<unsigned int>(kVmplPermDefinedMask)) != 0U) {
        return AuditResult::failure(
            RmpStatus::InvalidVmplPermissionMask,
            "RMPADJUST permission mask uses reserved bits");
    }

    const GpaKey key{request.asid, request.gpa};
    auto gpa_it = gpa_to_pfn_.find(key);
    if (gpa_it == gpa_to_pfn_.end()) {
        return AuditResult::failure(
            RmpStatus::RmpEntryNotFound,
            "RMPADJUST target (" + std::to_string(request.asid) + ", GPA " +
                format_hex(request.gpa) + ") has no assigned RMP entry");
    }

    auto entry_it = entries_.find(gpa_it->second);
    if (entry_it == entries_.end()) {
        return AuditResult::failure(RmpStatus::RmpEntryNotFound,
                                    "internal RMP map inconsistency");
    }
    RmpEntry& entry = entry_it->second;

    // Authority policy: VMPL numbering is 0 (highest privilege) .. 3 (lowest).
    // A requester may only redefine the permission ceiling of a strictly
    // lower-privilege target. This forbids a low VMPL from touching a higher
    // VMPL's mask and from modifying its own mask (the self-escalation path).
    if (request.requester_vmpl >= request.target_vmpl) {
        return AuditResult::failure(
            RmpStatus::VmplAuthorityViolation,
            "VMPL " + std::to_string(request.requester_vmpl) +
                " may not adjust VMPL " +
                std::to_string(request.target_vmpl) +
                "; only a strictly higher-privilege VMPL may tighten a "
                "lower-privilege mask");
    }

    const std::uint8_t current_mask =
        entry.vmpl_perm[request.target_vmpl];

    // RMPADJUST is a tightening operation: the new mask must be a bitwise
    // subset of the current mask. Any added read/write/execute bit is an
    // attempted privilege widening.
    const std::uint8_t added_bits =
        static_cast<std::uint8_t>(request.new_perm &
                                  static_cast<std::uint8_t>(~current_mask));
    if (added_bits != 0U) {
        return AuditResult::failure(
            RmpStatus::VmplPermissionWidening,
            "RMPADJUST would add permission bits 0x" +
                [&] {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "%x",
                                  static_cast<unsigned int>(added_bits));
                    return std::string(buffer);
                }() +
                " for VMPL " + std::to_string(request.target_vmpl));
    }

    entry.vmpl_perm[request.target_vmpl] = request.new_perm;
    return AuditResult::success(
        "RMPADJUST tightened VMPL " + std::to_string(request.target_vmpl) +
        " permissions to 0x" +
        [&] {
            char buffer[8];
            std::snprintf(buffer, sizeof(buffer), "%x",
                          static_cast<unsigned int>(request.new_perm));
            return std::string(buffer);
        }());
}

const RmpEntry* RmpAuditor::entry_at_pfn(std::uint64_t pfn) const {
    return find_covering(pfn);
}

const RmpEntry* RmpAuditor::entry_at_gpa(std::uint32_t asid,
                                         std::uint64_t gpa) const {
    auto gpa_it = gpa_to_pfn_.find(GpaKey{asid, gpa});
    if (gpa_it == gpa_to_pfn_.end()) {
        return nullptr;
    }
    auto entry_it = entries_.find(gpa_it->second);
    if (entry_it == entries_.end()) {
        return nullptr;
    }
    return &entry_it->second;
}

std::uint32_t RmpAuditor::owner_asid_at_pfn(std::uint64_t pfn) const {
    auto owner_it = frame_owner_.find(pfn);
    if (owner_it == frame_owner_.end()) {
        return 0;
    }
    return owner_it->second;
}

std::size_t RmpAuditor::assigned_entry_count() const noexcept {
    return entries_.size();
}

std::size_t RmpAuditor::covered_frame_count() const noexcept {
    return frame_owner_.size();
}

void RmpAuditor::clear() noexcept {
    entries_.clear();
    frame_owner_.clear();
    frame_base_.clear();
    gpa_to_pfn_.clear();
}

}  // namespace rmp_audit
