// SPDX-License-Identifier: MIT
//
// IommuController: the virtio-iommu control-plane + DMA translation kernel.
//
// The controller owns:
//   * device endpoints, each attached to at most one domain;
//   * address-space domains, each with a global page_size_mask (virtio
//     configuration bitmap) and a bypass attribute;
//   * one independent, non-overlapping IOVA interval tree per domain.
//
// All methods return virtio-iommu Status codes and never throw for the
// expected validation failures (allocation failures degrade to
// Status::NoMemory).  The kernel is intentionally single-threaded: a VMM
// event loop serializes control-queue processing and DMA translation, or
// the caller supplies external synchronization.

#ifndef VIRTIO_IOMMU_CONTROLLER_HPP
#define VIRTIO_IOMMU_CONTROLLER_HPP

#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

#include "virtio_iommu/interval_tree.hpp"
#include "virtio_iommu/types.hpp"

namespace virtio_iommu {

// One address space (domain).  MAP/UNMAP operate on the domain tree;
// endpoints are attached to a domain and share its translation rules.
struct Domain {
    std::uint32_t id = 0;

    // When true, endpoints attached to this domain bypass translation:
    // DMA addresses are used as physical addresses (identity passthrough)
    // and READ/WRITE/MMIO permission checks are skipped.
    bool bypass = false;

    // virtio-iommu page_size_mask bitmap (bit N <=> 2^N byte page).
    // The least significant set bit is the mandatory mapping granularity.
    std::uint64_t page_size_mask = kDefaultPageSizeMask;

    IntervalTree mappings;

    Domain() = default;
    explicit Domain(std::uint32_t domain_id) : id(domain_id) {}
};

class IommuController {
public:
    IommuController() = default;
    explicit IommuController(std::uint64_t page_size_mask)
        : global_page_size_mask_(page_size_mask) {}

    // ---- Global device configuration -------------------------------------

    // Set the device-wide page_size_mask.  It becomes the default for
    // domains created afterwards and is propagated to existing domains so
    // the whole controller shares one page-granularity configuration.
    void set_page_size_mask(std::uint64_t mask);
    std::uint64_t page_size_mask() const noexcept {
        return global_page_size_mask_;
    }

    // ---- Domain management ----------------------------------------------

    // Create an empty domain explicitly.  Returns Ok on creation, Busy if
    // a domain with the same id already exists.  Domains are also created
    // implicitly by ATTACH (and referenced by MAP/UNMAP must exist).
    Status create_domain(std::uint32_t domain_id, bool bypass = false);

    bool has_domain(std::uint32_t domain_id) const;
    Domain* domain(std::uint32_t domain_id);
    const Domain* domain(std::uint32_t domain_id) const;

    // Destroy a domain and reclaim its interval tree.  Every endpoint
    // attached to it becomes unattached.  Returns true if the domain existed.
    bool destroy_domain(std::uint32_t domain_id);

    std::size_t domain_count() const noexcept { return domains_.size(); }
    std::vector<std::uint32_t> domain_ids() const;

    // ---- Endpoint / domain attachment ------------------------------------

    bool has_endpoint(std::uint32_t endpoint_id) const;

    // Domain the endpoint is currently attached to, or kNoDomain when the
    // endpoint is unknown or unattached.
    std::uint32_t endpoint_domain(std::uint32_t endpoint_id) const;
    std::size_t endpoint_count() const noexcept { return endpoints_.size(); }
    std::vector<std::uint32_t> endpoint_ids() const;
    std::size_t attached_endpoint_count(std::uint32_t domain_id) const;

    // Process an ATTACH request.
    //
    // * Unknown attach flag bits -> Invalid.
    // * The endpoint is created on first use.
    // * Attaching an endpoint to the domain it already belongs to is an
    //   idempotent Ok (the BYPASS flag is applied to the domain).
    // * If the endpoint belongs to another domain, the old association is
    //   reclaimed first (single-ownership invariant) and the endpoint is
    //   switched to the new domain.  The old domain's mapping tree is kept
    //   because mappings are domain-scoped and may be shared/replayed.
    Status attach(std::uint32_t endpoint_id, std::uint32_t domain_id,
                  std::uint32_t attach_flags = 0);

    // Process a DETACH request.  Returns NotFound when the endpoint is
    // unknown, unattached, or attached to a different domain id.
    Status detach(std::uint32_t endpoint_id, std::uint32_t domain_id);

    // Remove an endpoint record entirely (device hot-unplug reclamation).
    // Any current attachment is released.
    void remove_endpoint(std::uint32_t endpoint_id);

    // ---- Mapping control plane -------------------------------------------

    // Process a MAP request for a domain.
    //
    // Rejected with Status::Invalid for unknown flag bits or
    // virt_start > virt_end; with Status::Range for alignment violations,
    // physical-address overflow, or any overlap with an existing interval.
    Status map(std::uint32_t domain_id,
               std::uint64_t virt_start, std::uint64_t virt_end,
               std::uint64_t phys_start, std::uint32_t map_flags);

    // Process a UNMAP request for a domain using the strict whole-segment
    // constraint.  Every mapping touched by [virt_start, virt_end] must be
    // fully covered; otherwise Status::Range is returned and no mapping is
    // removed (no fragment islands).  A range touching no mapping is a
    // successful no-op.
    Status unmap(std::uint32_t domain_id,
                 std::uint64_t virt_start, std::uint64_t virt_end,
                 std::size_t* removed_count = nullptr);

    // ---- DMA translation kernel -----------------------------------------

    // Translate one DMA address for the endpoint's current domain.
    TranslationResult translate(std::uint32_t endpoint_id,
                                std::uint64_t iova,
                                DmaAccess access) const;

    // Translate one DMA address in an explicit domain (useful for tests and
    // for domain-scoped paths).
    TranslationResult translate_domain(std::uint32_t domain_id,
                                         std::uint64_t iova,
                                         DmaAccess access) const;

    // Translate a whole DMA buffer [iova, iova+size).  The span must be
    // fully covered by mappings with the required permission; the result
    // contains one segment per covered mapping run (a cross-page/cross-map
    // DMA becomes multiple segments).  On failure the first uncovered or
    // permission-denied byte is reported.
    DmaTranslation translate_dma(std::uint32_t endpoint_id,
                                  std::uint64_t iova,
                                  std::uint64_t size,
                                  DmaAccess access) const;

    DmaTranslation translate_dma_domain(std::uint32_t domain_id,
                                         std::uint64_t iova,
                                         std::uint64_t size,
                                         DmaAccess access) const;

    // ---- Introspection ----------------------------------------------------

    // Return a copy of the domain's mappings ordered by virt_start.
    std::vector<Mapping> mappings(std::uint32_t domain_id) const;
    std::size_t mapping_count(std::uint32_t domain_id) const;

private:
    struct EndpointRecord {
        std::uint32_t id = 0;
        std::uint32_t domain_id = kNoDomain;
    };

    static bool mapping_allows(const Mapping& mapping, DmaAccess access) noexcept;
    static TranslationResult translate_in_domain(const Domain& domain,
                                                  std::uint64_t iova,
                                                  DmaAccess access);
    static DmaTranslation translate_dma_in_domain(const Domain& domain,
                                                    std::uint64_t iova,
                                                    std::uint64_t size,
                                                    DmaAccess access);

    std::map<std::uint32_t, Domain> domains_;
    std::map<std::uint32_t, EndpointRecord> endpoints_;
    std::uint64_t global_page_size_mask_ = kDefaultPageSizeMask;
};

}  // namespace virtio_iommu

#endif  // VIRTIO_IOMMU_CONTROLLER_HPP
