// SPDX-License-Identifier: MIT

#include "virtio_iommu/controller.hpp"

#include <algorithm>
#include <limits>
#include <new>
#include <utility>

namespace virtio_iommu {

void IommuController::set_page_size_mask(std::uint64_t mask) {
    global_page_size_mask_ = mask;
    for (auto& entry : domains_) {
        entry.second.page_size_mask = mask;
    }
}

Status IommuController::create_domain(std::uint32_t domain_id, bool bypass) {
    auto result = domains_.emplace(domain_id, Domain(domain_id));
    if (!result.second) {
        return Status::Busy;
    }
    Domain& domain = result.first->second;
    domain.page_size_mask = global_page_size_mask_;
    domain.bypass = bypass;
    return Status::Ok;
}

bool IommuController::has_domain(std::uint32_t domain_id) const {
    return domains_.find(domain_id) != domains_.end();
}

Domain* IommuController::domain(std::uint32_t domain_id) {
    auto it = domains_.find(domain_id);
    return it == domains_.end() ? nullptr : &it->second;
}

const Domain* IommuController::domain(std::uint32_t domain_id) const {
    auto it = domains_.find(domain_id);
    return it == domains_.end() ? nullptr : &it->second;
}

bool IommuController::destroy_domain(std::uint32_t domain_id) {
    auto it = domains_.find(domain_id);
    if (it == domains_.end()) {
        return false;
    }
    for (auto& endpoint_entry : endpoints_) {
        if (endpoint_entry.second.domain_id == domain_id) {
            endpoint_entry.second.domain_id = kNoDomain;
        }
    }
    domains_.erase(it);
    return true;
}

std::vector<std::uint32_t> IommuController::domain_ids() const {
    std::vector<std::uint32_t> ids;
    ids.reserve(domains_.size());
    for (const auto& entry : domains_) {
        ids.push_back(entry.first);
    }
    return ids;
}

bool IommuController::has_endpoint(std::uint32_t endpoint_id) const {
    return endpoints_.find(endpoint_id) != endpoints_.end();
}

std::uint32_t IommuController::endpoint_domain(std::uint32_t endpoint_id) const {
    auto it = endpoints_.find(endpoint_id);
    return it == endpoints_.end() ? kNoDomain : it->second.domain_id;
}

std::vector<std::uint32_t> IommuController::endpoint_ids() const {
    std::vector<std::uint32_t> ids;
    ids.reserve(endpoints_.size());
    for (const auto& entry : endpoints_) {
        ids.push_back(entry.first);
    }
    return ids;
}

std::size_t IommuController::attached_endpoint_count(std::uint32_t domain_id) const {
    std::size_t count = 0;
    for (const auto& entry : endpoints_) {
        if (entry.second.domain_id == domain_id) {
            ++count;
        }
    }
    return count;
}

Status IommuController::attach(std::uint32_t endpoint_id,
                              std::uint32_t domain_id,
                              std::uint32_t attach_flags) {
    if ((attach_flags & ~kAttachFlagKnownMask) != 0) {
        return Status::Invalid;
    }

    // ATTACH implicitly creates the target domain, matching the wire model
    // where domain ids are allocated by the driver and first referenced by
    // an ATTACH/MAP request.
    auto domain_result = domains_.emplace(domain_id, Domain(domain_id));
    if (domain_result.second) {
        domain_result.first->second.page_size_mask = global_page_size_mask_;
    }
    Domain& domain = domain_result.first->second;
    if ((attach_flags & kAttachFlagBypass) != 0) {
        domain.bypass = true;
    }

    EndpointRecord& endpoint = endpoints_[endpoint_id];
    endpoint.id = endpoint_id;

    if (endpoint.domain_id == domain_id) {
        // Idempotent re-ATTACH to the same domain.
        return Status::Ok;
    }

    // Switch path: release the endpoint's previous domain association before
    // installing the new one.  This enforces the single-domain ownership
    // invariant and reclaims the old attachment slot.  The old domain's
    // mapping tree is untouched because mappings are domain-scoped.
    endpoint.domain_id = domain_id;
    return Status::Ok;
}

Status IommuController::detach(std::uint32_t endpoint_id,
                             std::uint32_t domain_id) {
    auto endpoint_it = endpoints_.find(endpoint_id);
    if (endpoint_it == endpoints_.end()) {
        return Status::NotFound;
    }
    EndpointRecord& endpoint = endpoint_it->second;
    if (endpoint.domain_id == kNoDomain || endpoint.domain_id != domain_id) {
        return Status::NotFound;
    }
    endpoint.domain_id = kNoDomain;
    return Status::Ok;
}

void IommuController::remove_endpoint(std::uint32_t endpoint_id) {
    endpoints_.erase(endpoint_id);
}

Status IommuController::map(std::uint32_t domain_id,
                          std::uint64_t virt_start,
                          std::uint64_t virt_end,
                          std::uint64_t phys_start,
                          std::uint32_t map_flags) {
    auto domain_it = domains_.find(domain_id);
    if (domain_it == domains_.end()) {
        return Status::NotFound;
    }
    Domain& domain = domain_it->second;

    // Unknown flag bits are a malformed request, independent of range.
    if ((map_flags & ~kMapFlagKnownMask) != 0) {
        return Status::Invalid;
    }

    // Inclusive range must be ordered.
    if (virt_start > virt_end) {
        return Status::Invalid;
    }

    // Physical endpoint is phys_start + (virt_end - virt_start); reject u64
    // wraparound ("physical address overflow").
    const std::uint64_t virtual_distance = virt_end - virt_start;
    if (phys_start > std::numeric_limits<std::uint64_t>::max() - virtual_distance) {
        return Status::Range;
    }

    // Page granularity alignment: start addresses and phys_start must be
    // granularity-aligned and the inclusive virtual end must be the last
    // byte of a granularity-sized block ((virt_end + 1) aligned).
    const std::uint64_t align_mask = page_alignment_mask(domain.page_size_mask);
    if ((virt_start & align_mask) != 0 || (phys_start & align_mask) != 0 ||
        ((virt_end + 1) & align_mask) != 0) {
        return Status::Range;
    }

    // Any overlap with an existing interval in this domain is rejected.
    if (domain.mappings.first_overlap(virt_start, virt_end) != nullptr) {
        return Status::Range;
    }

    Mapping mapping;
    mapping.virt_start = virt_start;
    mapping.virt_end = virt_end;
    mapping.phys_start = phys_start;
    mapping.flags = map_flags;

    try {
        if (!domain.mappings.insert(mapping)) {
            // Defensive: the checks above guarantee insertion succeeds.
            return Status::Range;
        }
    } catch (const std::bad_alloc&) {
        return Status::NoMemory;
    }
    return Status::Ok;
}

Status IommuController::unmap(std::uint32_t domain_id,
                             std::uint64_t virt_start,
                             std::uint64_t virt_end,
                             std::size_t* removed_count) {
    auto domain_it = domains_.find(domain_id);
    if (domain_it == domains_.end()) {
        return Status::NotFound;
    }
    if (virt_start > virt_end) {
        return Status::Invalid;
    }

    IntervalTree::UnmapOutcome outcome =
        domain_it->second.mappings.unmap_whole(virt_start, virt_end, removed_count);
    switch (outcome) {
        case IntervalTree::UnmapOutcome::Removed:
        case IntervalTree::UnmapOutcome::NoMatch:
            return Status::Ok;
        case IntervalTree::UnmapOutcome::Partial:
            return Status::Range;
    }
    return Status::Invalid;  // unreachable
}

bool IommuController::mapping_allows(const Mapping& mapping, DmaAccess access) noexcept {
    if (access == DmaAccess::Write) {
        return (mapping.flags & kMapFlagWrite) != 0;
    }
    return (mapping.flags & kMapFlagRead) != 0;
}

TranslationResult IommuController::translate_in_domain(const Domain& domain,
                                                       std::uint64_t iova,
                                                       DmaAccess access) {
    if (domain.bypass) {
        // Bypass mode: no page-table walk and no permission enforcement;
        // the DMA address is the physical address (identity mapping).
        return TranslationResult::success(iova, iova, 0);
    }

    const Mapping* mapping = domain.mappings.find_containing(iova);
    if (mapping == nullptr) {
        return TranslationResult::failure(FaultReason::Unmapped, iova);
    }
    if (!mapping_allows(*mapping, access)) {
        return TranslationResult::failure(FaultReason::PermissionDenied, iova);
    }

    const std::uint64_t phys = mapping->phys_start + (iova - mapping->virt_start);
    return TranslationResult::success(iova, phys, mapping->flags);
}

TranslationResult IommuController::translate(std::uint32_t endpoint_id,
                                             std::uint64_t iova,
                                             DmaAccess access) const {
    auto endpoint_it = endpoints_.find(endpoint_id);
    if (endpoint_it == endpoints_.end()) {
        return TranslationResult::failure(FaultReason::NoEndpoint, iova);
    }
    return translate_domain(endpoint_it->second.domain_id, iova, access);
}

TranslationResult IommuController::translate_domain(std::uint32_t domain_id,
                                                   std::uint64_t iova,
                                                   DmaAccess access) const {
    auto domain_it = domains_.find(domain_id);
    if (domain_it == domains_.end()) {
        return TranslationResult::failure(FaultReason::NoDomain, iova);
    }
    return translate_in_domain(domain_it->second, iova, access);
}

DmaTranslation IommuController::translate_dma_in_domain(const Domain& domain,
                                                         std::uint64_t iova,
                                                         std::uint64_t size,
                                                         DmaAccess access) {
    if (size == 0) {
        DmaTranslation empty;
        empty.ok = true;  // zero-length DMA: nothing to translate
        return empty;
    }
    if (iova > std::numeric_limits<std::uint64_t>::max() - (size - 1)) {
        return DmaTranslation::failure(FaultReason::AddressOverflow, iova);
    }
    const std::uint64_t span_end = iova + size - 1;

    if (domain.bypass) {
        DmaTranslation result;
        result.ok = true;
        result.segments.push_back(DmaSegment{iova, size, iova, 0});
        return result;
    }

    DmaTranslation result;
    std::uint64_t position = iova;
    const std::vector<Mapping> touched = domain.mappings.overlaps(iova, span_end);

    for (const Mapping& mapping : touched) {
        if (position > span_end) {
            break;
        }
        if (mapping.virt_end < position) {
            continue;
        }
        if (mapping.virt_start > position) {
            // Gap between the current cursor and this mapping: the DMA span
            // touches an unmapped IOVA region.
            return DmaTranslation::failure(FaultReason::Unmapped, position);
        }
        if (!mapping_allows(mapping, access)) {
            return DmaTranslation::failure(FaultReason::PermissionDenied, position);
        }

        const std::uint64_t segment_end = std::min(span_end, mapping.virt_end);
        DmaSegment segment;
        segment.iova_start = position;
        segment.size = segment_end - position + 1;
        segment.phys_start = mapping.phys_start + (position - mapping.virt_start);
        segment.flags = mapping.flags;
        result.segments.push_back(segment);

        if (segment_end == span_end) {
            result.ok = true;
            return result;
        }
        position = segment_end + 1;  // segment_end < span_end <= MAX => no wrap
    }

    if (position <= span_end) {
        return DmaTranslation::failure(FaultReason::Unmapped, position);
    }
    result.ok = true;
    return result;
}

DmaTranslation IommuController::translate_dma(std::uint32_t endpoint_id,
                                              std::uint64_t iova,
                                              std::uint64_t size,
                                              DmaAccess access) const {
    auto endpoint_it = endpoints_.find(endpoint_id);
    if (endpoint_it == endpoints_.end()) {
        return DmaTranslation::failure(FaultReason::NoEndpoint, iova);
    }
    return translate_dma_domain(endpoint_it->second.domain_id, iova, size, access);
}

DmaTranslation IommuController::translate_dma_domain(std::uint32_t domain_id,
                                                      std::uint64_t iova,
                                                      std::uint64_t size,
                                                      DmaAccess access) const {
    auto domain_it = domains_.find(domain_id);
    if (domain_it == domains_.end()) {
        return DmaTranslation::failure(FaultReason::NoDomain, iova);
    }
    return translate_dma_in_domain(domain_it->second, iova, size, access);
}

std::vector<Mapping> IommuController::mappings(std::uint32_t domain_id) const {
    std::vector<Mapping> result;
    auto domain_it = domains_.find(domain_id);
    if (domain_it == domains_.end()) {
        return result;
    }
    result.reserve(domain_it->second.mappings.size());
    for (const auto& entry : domain_it->second.mappings) {
        result.push_back(entry.second);
    }
    return result;
}

std::size_t IommuController::mapping_count(std::uint32_t domain_id) const {
    auto domain_it = domains_.find(domain_id);
    return domain_it == domains_.end() ? 0 : domain_it->second.mappings.size();
}

}  // namespace virtio_iommu
