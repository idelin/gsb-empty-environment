// SPDX-License-Identifier: MIT
//
// Unit tests for the virtio-iommu isolation component.
//
// The four headline scenarios required by the task are:
//   * partial UNMAP rejection (no fragment islands);
//   * overlapping MAP rejection;
//   * bypass permission boundary;
//   * cross-page DMA translation failure.
// plus attachment switching, the full MAP validation matrix and the raw
// virtio-iommu wire codec.

#include <cstdint>
#include <vector>

#include "test_framework.hpp"
#include "virtio_iommu.hpp"

using namespace virtio_iommu;

namespace {

constexpr std::uint64_t kPage = 0x1000ULL;

void expect_status(Status actual, Status expected, const char* what) {
    VIOMMU_CHECK_EQ(status_code(actual), status_code(expected));
    if (actual != expected) {
        std::printf("    [%s] expected %s (%u), got %s (%u)\n", what,
                    status_name(expected), static_cast<unsigned>(status_code(expected)),
                    status_name(actual), static_cast<unsigned>(status_code(actual)));
    }
}

}  // namespace

VIOMMU_TEST_CASE(spec_wire_constants_match) {
    VIOMMU_CHECK_EQ(VIRTIO_IOMMU_S_OK, 0x00u);
    VIOMMU_CHECK_EQ(VIRTIO_IOMMU_S_INVAL, 0x02u);
    VIOMMU_CHECK_EQ(VIRTIO_IOMMU_S_NOMEM, 0x03u);
    VIOMMU_CHECK_EQ(VIRTIO_IOMMU_S_NOTFOUND, 0x04u);
    VIOMMU_CHECK_EQ(VIRTIO_IOMMU_S_BUSY, 0x05u);
    VIOMMU_CHECK_EQ(VIRTIO_IOMMU_S_RANGE, 0x06u);

    VIOMMU_CHECK_EQ(kRequestAttach, 0x01u);
    VIOMMU_CHECK_EQ(kRequestDetach, 0x02u);
    VIOMMU_CHECK_EQ(kRequestMap, 0x03u);
    VIOMMU_CHECK_EQ(kRequestUnmap, 0x04u);

    VIOMMU_CHECK_EQ(kMapFlagRead, 1u);
    VIOMMU_CHECK_EQ(kMapFlagWrite, 2u);
    VIOMMU_CHECK_EQ(kMapFlagMmio, 4u);
    VIOMMU_CHECK_EQ(kMapFlagKnownMask, 0x7u);
    VIOMMU_CHECK_EQ(kAttachFlagBypass, 0x1u);

    VIOMMU_CHECK_EQ(page_granularity(kDefaultPageSizeMask), kPage);
    VIOMMU_CHECK_EQ(page_granularity(1ULL << 21), 0x200000ULL);
    VIOMMU_CHECK(is_aligned_to_granule(0x1000, kDefaultPageSizeMask));
    VIOMMU_CHECK(!is_aligned_to_granule(0x1001, kDefaultPageSizeMask));
}

VIOMMU_TEST_CASE(attach_detach_switch_and_reclamation) {
    IommuController controller;

    VIOMMU_CHECK_EQ(controller.endpoint_domain(10), kNoDomain);

    // ATTACH implicitly creates the domain.
    expect_status(controller.attach(10, 100), Status::Ok, "attach");
    VIOMMU_CHECK(controller.has_domain(100));
    VIOMMU_CHECK_EQ(controller.endpoint_domain(10), std::uint32_t{100});
    VIOMMU_CHECK_EQ(controller.attached_endpoint_count(100), std::size_t{1});

    // Idempotent re-ATTACH to the same domain.
    expect_status(controller.attach(10, 100), Status::Ok, "reattach-same");
    VIOMMU_CHECK_EQ(controller.attached_endpoint_count(100), std::size_t{1});

    // Unknown ATTACH flag bits are INVAL.
    expect_status(controller.attach(10, 100, 0x2u), Status::Invalid, "attach-flags");

    // Give domain 100 a mapping that must survive the endpoint switch.
    expect_status(controller.map(100, 0x0, 0xFFF, 0x100000,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::Ok, "map-old-domain");
    VIOMMU_CHECK_EQ(controller.mapping_count(100), std::size_t{1});

    // Re-ATTACH to a new domain: switch with old association reclaimed.
    expect_status(controller.attach(10, 200), Status::Ok, "switch-attach");
    VIOMMU_CHECK_EQ(controller.endpoint_domain(10), std::uint32_t{200});
    VIOMMU_CHECK_EQ(controller.attached_endpoint_count(100), std::size_t{0});
    VIOMMU_CHECK_EQ(controller.attached_endpoint_count(200), std::size_t{1});
    // Domain-scoped mapping tree of the old domain is preserved.
    VIOMMU_CHECK_EQ(controller.mapping_count(100), std::size_t{1});

    // DETACH must name the current domain.
    expect_status(controller.detach(10, 100), Status::NotFound, "detach-wrong-domain");
    expect_status(controller.detach(999, 200), Status::NotFound, "detach-unknown-endpoint");
    expect_status(controller.detach(10, 200), Status::Ok, "detach");
    VIOMMU_CHECK_EQ(controller.endpoint_domain(10), kNoDomain);
    expect_status(controller.detach(10, 200), Status::NotFound, "detach-again");

    // Re-attach after detach works.
    expect_status(controller.attach(10, 200), Status::Ok, "reattach-after-detach");
    VIOMMU_CHECK_EQ(controller.endpoint_domain(10), std::uint32_t{200});

    // Hot-unplug reclamation removes the endpoint record entirely.
    controller.remove_endpoint(10);
    VIOMMU_CHECK(!controller.has_endpoint(10));
    TranslationResult gone = controller.translate(10, 0x0, DmaAccess::Read);
    VIOMMU_CHECK(!gone.ok);
    VIOMMU_CHECK(gone.fault == FaultReason::NoEndpoint);

    // destroy_domain reclaims the tree and releases attached endpoints.
    expect_status(controller.create_domain(300, false), Status::Ok, "create-domain");
    expect_status(controller.create_domain(300, false), Status::Busy, "create-domain-dup");
    expect_status(controller.attach(11, 300), Status::Ok, "attach-300");
    VIOMMU_CHECK(controller.destroy_domain(300));
    VIOMMU_CHECK(!controller.has_domain(300));
    VIOMMU_CHECK_EQ(controller.endpoint_domain(11), kNoDomain);
    VIOMMU_CHECK(!controller.destroy_domain(300));
}

VIOMMU_TEST_CASE(map_validation_matrix) {
    IommuController controller;
    expect_status(controller.attach(1, 1), Status::Ok, "attach");

    // Unknown domain.
    expect_status(controller.map(999, 0x0, 0xFFF, 0x100000,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::NotFound, "map-no-domain");

    // Unknown flag bits.
    expect_status(controller.map(1, 0x0, 0xFFF, 0x100000, 0x8u),
                   Status::Invalid, "map-flag-bit3");
    expect_status(controller.map(1, 0x0, 0xFFF, 0x100000, 0x100u),
                   Status::Invalid, "map-flag-high");

    // virt_start > virt_end.
    expect_status(controller.map(1, 0x1000, 0xFFF, 0x100000,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::Invalid, "map-reversed");

    // virt_start not aligned to the 4 KiB granule.
    expect_status(controller.map(1, 0x1001, 0x1FFF, 0x100000,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::Range, "map-virt-misaligned");

    // phys_start not aligned.
    expect_status(controller.map(1, 0x0, 0xFFF, 0x100001,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::Range, "map-phys-misaligned");

    // Inclusive end not on a granule boundary (4097-byte range).
    expect_status(controller.map(1, 0x0, 0x1000, 0x100000,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::Range, "map-length-not-page-multiple");

    // Physical address overflow: aligned endpoints but phys+span wraps u64.
    expect_status(controller.map(1, 0x0, 0x1FFF, 0xFFFFFFFFFFFFF000ULL,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::Range, "map-phys-overflow");

    // A well-formed map with READ|WRITE succeeds.
    expect_status(controller.map(1, 0x0, 0xFFF, 0x100000,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::Ok, "map-ok-rw");
    VIOMMU_CHECK_EQ(controller.mapping_count(1), std::size_t{1});

    // Zero protection flags are known and accepted; translation denies both.
    expect_status(controller.map(1, 0x2000, 0x2FFF, 0x200000, 0u),
                   Status::Ok, "map-flags-zero");
    TranslationResult no_perm = controller.translate_domain(1, 0x2000, DmaAccess::Read);
    VIOMMU_CHECK(!no_perm.ok);
    VIOMMU_CHECK(no_perm.fault == FaultReason::PermissionDenied);

    // MMIO flag is recorded and surfaced by translation.
    expect_status(controller.map(1, 0x3000, 0x3FFF, 0xA0000000ULL,
                                 kMapFlagWrite | kMapFlagMmio),
                   Status::Ok, "map-mmio");
    const std::vector<Mapping> mappings = controller.mappings(1);
    VIOMMU_CHECK_EQ(mappings.size(), std::size_t{3});
    VIOMMU_CHECK((mappings[2].flags & kMapFlagMmio) != 0);
    TranslationResult mmio = controller.translate_domain(1, 0x3000, DmaAccess::Write);
    VIOMMU_CHECK(mmio.ok);
    VIOMMU_CHECK(mmio.is_mmio);
    VIOMMU_CHECK_EQ(mmio.phys, 0xA0000000ULL);

    // Global mask propagates to existing domains; a 2 MiB granule rejects
    // 4 KiB-aligned but not 2 MiB-aligned physical addresses.
    controller.set_page_size_mask(1ULL << 21);
    VIOMMU_CHECK_EQ(controller.domain(1)->page_size_mask, (1ULL << 21));
    IommuController huge_controller(1ULL << 21);
    expect_status(huge_controller.attach(2, 2), Status::Ok, "attach-huge");
    expect_status(huge_controller.map(2, 0x0, 0x1FFFFF, 0x100000,
                                     kMapFlagRead | kMapFlagWrite),
                   Status::Range, "map-2m-phys-misaligned");
    expect_status(huge_controller.map(2, 0x0, 0x1FFFFF, 0x200000,
                                     kMapFlagRead | kMapFlagWrite),
                   Status::Ok, "map-2m-ok");

    // Multi-bit mask: least significant set bit (4 KiB) is the granule.
    IommuController mixed_controller((1ULL << 12) | (1ULL << 21));
    expect_status(mixed_controller.attach(3, 3), Status::Ok, "attach-mixed");
    expect_status(mixed_controller.map(3, 0x0, 0xFFF, 0x100000,
                                      kMapFlagRead | kMapFlagWrite),
                   Status::Ok, "map-mixed-4k");
}

VIOMMU_TEST_CASE(overlapping_mappings_are_rejected) {
    // Direct interval-tree semantics at byte granularity.
    IntervalTree tree;
    Mapping base{100, 200, 0x1000, kMapFlagRead};
    VIOMMU_CHECK(tree.insert(base));

    Mapping contained{120, 180, 0x2000, kMapFlagRead};
    VIOMMU_CHECK(!tree.insert(contained));
    Mapping overlap_right{150, 250, 0x3000, kMapFlagRead};
    VIOMMU_CHECK(!tree.insert(overlap_right));
    Mapping overlap_left{50, 150, 0x4000, kMapFlagRead};
    VIOMMU_CHECK(!tree.insert(overlap_left));
    Mapping exact{100, 200, 0x5000, kMapFlagRead};
    VIOMMU_CHECK(!tree.insert(exact));
    // Inclusive ranges share endpoint 200 -> overlap.
    Mapping shared_endpoint{200, 300, 0x6000, kMapFlagRead};
    VIOMMU_CHECK(!tree.insert(shared_endpoint));
    // Truly adjacent ranges are disjoint.
    Mapping adjacent{201, 300, 0x7000, kMapFlagRead};
    VIOMMU_CHECK(tree.insert(adjacent));
    VIOMMU_CHECK_EQ(tree.size(), std::size_t{2});
    VIOMMU_CHECK(tree.first_overlap(199, 201) != nullptr);
    VIOMMU_CHECK(tree.find_containing(250) != nullptr);
    VIOMMU_CHECK(tree.find_containing(301) == nullptr);

    // Controller-level page-granularity overlap matrix.
    IommuController controller;
    expect_status(controller.attach(1, 1), Status::Ok, "attach");
    expect_status(controller.map(1, 0x1000, 0x2FFF, 0x100000,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::Ok, "map-base-2pages");

    expect_status(controller.map(1, 0x1000, 0x1FFF, 0x200000,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::Range, "overlap-exact-page");
    expect_status(controller.map(1, 0x2000, 0x2FFF, 0x300000,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::Range, "overlap-second-page");
    expect_status(controller.map(1, 0x0, 0x2FFF, 0x400000,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::Range, "overlap-containing");
    expect_status(controller.map(1, 0x2000, 0x3FFF, 0x500000,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::Range, "overlap-partial-right");
    expect_status(controller.map(1, 0x0, 0x1FFF, 0x600000,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::Range, "overlap-partial-left");

    // Adjacent page ranges do not overlap and are accepted.
    expect_status(controller.map(1, 0x0, 0xFFF, 0x700000,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::Ok, "adjacent-left");
    expect_status(controller.map(1, 0x3000, 0x3FFF, 0x800000,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::Ok, "adjacent-right");

    // Only the base plus the two adjacent intervals were inserted.
    VIOMMU_CHECK_EQ(controller.mapping_count(1), std::size_t{3});
    const std::vector<Mapping> mappings = controller.mappings(1);
    VIOMMU_CHECK_EQ(mappings[0].virt_start, 0x0ULL);
    VIOMMU_CHECK_EQ(mappings[1].virt_start, 0x1000ULL);
    VIOMMU_CHECK_EQ(mappings[2].virt_start, 0x3000ULL);
}

VIOMMU_TEST_CASE(partial_unmap_is_rejected_without_fragments) {
    IommuController controller;
    expect_status(controller.attach(1, 1), Status::Ok, "attach");

    // One two-page mapping node.
    expect_status(controller.map(1, 0x0, 0x1FFF, 0x100000,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::Ok, "map-2pages");

    std::size_t removed = 999;

    // Middle slice cutting through the single mapping.
    expect_status(controller.unmap(1, 0x1000, 0x1FFF, &removed),
                   Status::Range, "unmap-middle");
    VIOMMU_CHECK_EQ(removed, std::size_t{0});

    // Local slice at the left edge (only the first page of the node).
    expect_status(controller.unmap(1, 0x0, 0xFFF, &removed),
                   Status::Range, "unmap-left-edge");
    VIOMMU_CHECK_EQ(removed, std::size_t{0});

    // Arbitrary byte-granular cut inside the node.
    expect_status(controller.unmap(1, 0x100, 0x200, &removed),
                   Status::Range, "unmap-byte-cut");
    VIOMMU_CHECK_EQ(removed, std::size_t{0});

    // The tree must be untouched: exactly the original interval remains,
    // with its original endpoints and translation behaviour.
    VIOMMU_CHECK_EQ(controller.mapping_count(1), std::size_t{1});
    const std::vector<Mapping> mappings = controller.mappings(1);
    VIOMMU_CHECK_EQ(mappings[0].virt_start, 0x0ULL);
    VIOMMU_CHECK_EQ(mappings[0].virt_end, 0x1FFFULL);
    VIOMMU_CHECK_EQ(mappings[0].phys_start, 0x100000ULL);
    VIOMMU_CHECK_EQ(mappings[0].flags,
                    (kMapFlagRead | kMapFlagWrite));

    TranslationResult head = controller.translate(1, 0x0, DmaAccess::Read);
    VIOMMU_CHECK(head.ok);
    VIOMMU_CHECK_EQ(head.phys, 0x100000ULL);
    TranslationResult tail = controller.translate(1, 0x1FFF, DmaAccess::Write);
    VIOMMU_CHECK(tail.ok);
    VIOMMU_CHECK_EQ(tail.phys, 0x101FFFULL);

    // Add a second whole node; a request that fully covers node 2 but only
    // partially touches node 1 must still be rejected atomically.
    expect_status(controller.map(1, 0x2000, 0x2FFF, 0x200000,
                                 kMapFlagRead | kMapFlagWrite),
                   Status::Ok, "map-second-node");
    expect_status(controller.unmap(1, 0x1000, 0x2FFF, &removed),
                   Status::Range, "unmap-covers-one-whole-one-partial");
    VIOMMU_CHECK_EQ(removed, std::size_t{0});
    VIOMMU_CHECK_EQ(controller.mapping_count(1), std::size_t{2});

    // A request that exactly covers every touched segment succeeds and
    // reclaims both intervals.
    expect_status(controller.unmap(1, 0x0, 0x2FFF, &removed),
                   Status::Ok, "unmap-whole-span");
    VIOMMU_CHECK_EQ(removed, std::size_t{2});
    VIOMMU_CHECK_EQ(controller.mapping_count(1), std::size_t{0});

    // Unmapping an empty range is an idempotent no-op.
    expect_status(controller.unmap(1, 0x0, 0xFFF, &removed),
                   Status::Ok, "unmap-no-match");
    VIOMMU_CHECK_EQ(removed, std::size_t{0});

    // Domain and ordering errors.
    expect_status(controller.unmap(999, 0x0, 0xFFF), Status::NotFound,
                   "unmap-no-domain");
    expect_status(controller.unmap(1, 0x2000, 0x1000), Status::Invalid,
                   "unmap-reversed");
}

VIOMMU_TEST_CASE(bypass_permission_boundary) {
    IommuController controller;
    constexpr std::uint32_t kEpBypass = 1;
    constexpr std::uint32_t kEpProtected = 2;
    constexpr std::uint32_t kEpSwitch = 3;
    constexpr std::uint32_t kDomainBypass = 10;
    constexpr std::uint32_t kDomainProtected = 20;

    expect_status(controller.attach(kEpBypass, kDomainBypass,
                                    kAttachFlagBypass),
                   Status::Ok, "attach-bypass");
    expect_status(controller.attach(kEpProtected, kDomainProtected),
                   Status::Ok, "attach-protected");

    VIOMMU_CHECK(controller.domain(kDomainBypass)->bypass);
    VIOMMU_CHECK(!controller.domain(kDomainProtected)->bypass);

    // Protected domain: read-only page and write-only MMIO page.
    expect_status(controller.map(kDomainProtected, 0x0, 0xFFF, 0x500000,
                                 kMapFlagRead),
                   Status::Ok, "map-read-only");
    expect_status(controller.map(kDomainProtected, 0x1000, 0x1FFF, 0x600000,
                                 kMapFlagWrite | kMapFlagMmio),
                   Status::Ok, "map-mmio-write");

    // Bypass domain has no mappings at all: every address passes through
    // identity with no permission or attribute checks.
    TranslationResult bypass_write =
        controller.translate(kEpBypass, 0xDEADBEEFULL, DmaAccess::Write);
    VIOMMU_CHECK(bypass_write.ok);
    VIOMMU_CHECK_EQ(bypass_write.phys, 0xDEADBEEFULL);
    VIOMMU_CHECK(!bypass_write.is_mmio);
    VIOMMU_CHECK_EQ(bypass_write.mapping_flags, 0u);

    TranslationResult bypass_read =
        controller.translate(kEpBypass, 0x123456789ULL, DmaAccess::Read);
    VIOMMU_CHECK(bypass_read.ok);
    VIOMMU_CHECK_EQ(bypass_read.phys, 0x123456789ULL);

    DmaTranslation bypass_dma =
        controller.translate_dma(kEpBypass, 0xFF0, 0x2000, DmaAccess::Write);
    VIOMMU_CHECK(bypass_dma.ok);
    VIOMMU_CHECK_EQ(bypass_dma.segments.size(), std::size_t{1});
    VIOMMU_CHECK_EQ(bypass_dma.segments[0].phys_start, 0xFF0ULL);
    VIOMMU_CHECK_EQ(bypass_dma.segments[0].size, 0x2000ULL);

    // A zero-length DMA is a successful empty translation on any domain.
    DmaTranslation zero_bypass =
        controller.translate_dma(kEpBypass, 0x1000, 0, DmaAccess::Read);
    VIOMMU_CHECK(zero_bypass.ok);
    VIOMMU_CHECK_EQ(zero_bypass.segments.size(), std::size_t{0});
    DmaTranslation zero_protected =
        controller.translate_dma(kEpProtected, 0x0, 0, DmaAccess::Write);
    VIOMMU_CHECK(zero_protected.ok);
    VIOMMU_CHECK_EQ(zero_protected.segments.size(), std::size_t{0});

    // Protected side of the boundary: flag enforcement.
    TranslationResult read_ok =
        controller.translate(kEpProtected, 0x0, DmaAccess::Read);
    VIOMMU_CHECK(read_ok.ok);
    VIOMMU_CHECK_EQ(read_ok.phys, 0x500000ULL);

    TranslationResult write_denied =
        controller.translate(kEpProtected, 0x0, DmaAccess::Write);
    VIOMMU_CHECK(!write_denied.ok);
    VIOMMU_CHECK(write_denied.fault == FaultReason::PermissionDenied);
    VIOMMU_CHECK_EQ(write_denied.fault_address, 0x0ULL);

    TranslationResult mmio_read_denied =
        controller.translate(kEpProtected, 0x1000, DmaAccess::Read);
    VIOMMU_CHECK(!mmio_read_denied.ok);
    VIOMMU_CHECK(mmio_read_denied.fault == FaultReason::PermissionDenied);

    TranslationResult mmio_write_ok =
        controller.translate(kEpProtected, 0x1000, DmaAccess::Write);
    VIOMMU_CHECK(mmio_write_ok.ok);
    VIOMMU_CHECK(mmio_write_ok.is_mmio);
    VIOMMU_CHECK_EQ(mmio_write_ok.phys, 0x600000ULL);

    TranslationResult unmapped =
        controller.translate(kEpProtected, 0x2000, DmaAccess::Read);
    VIOMMU_CHECK(!unmapped.ok);
    VIOMMU_CHECK(unmapped.fault == FaultReason::Unmapped);

    // Switching an endpoint from bypass to protected moves it across the
    // permission boundary; the bypass attribute is domain-scoped and is not
    // carried by the endpoint.
    expect_status(controller.attach(kEpSwitch, kDomainBypass,
                                    kAttachFlagBypass),
                   Status::Ok, "switch-ep-bypass");
    VIOMMU_CHECK(controller.translate(kEpSwitch, 0x4242, DmaAccess::Write).ok);
    expect_status(controller.attach(kEpSwitch, kDomainProtected),
                   Status::Ok, "switch-ep-protected");
    VIOMMU_CHECK_EQ(controller.endpoint_domain(kEpSwitch), kDomainProtected);
    TranslationResult switched_denied =
        controller.translate(kEpSwitch, 0x0, DmaAccess::Write);
    VIOMMU_CHECK(!switched_denied.ok);
    VIOMMU_CHECK(switched_denied.fault == FaultReason::PermissionDenied);

    // Switching back to the bypass domain restores identity passthrough.
    expect_status(controller.attach(kEpSwitch, kDomainBypass,
                                    kAttachFlagBypass),
                   Status::Ok, "switch-ep-back-bypass");
    TranslationResult switched_bypass =
        controller.translate(kEpSwitch, 0x9999, DmaAccess::Write);
    VIOMMU_CHECK(switched_bypass.ok);
    VIOMMU_CHECK_EQ(switched_bypass.phys, 0x9999ULL);

    // Moving the protected endpoint itself into the bypass domain lifts
    // enforcement while the protected domain's mappings remain intact.
    expect_status(controller.attach(kEpProtected, kDomainBypass),
                   Status::Ok, "move-protected-to-bypass");
    VIOMMU_CHECK(controller.translate(kEpProtected, 0x0, DmaAccess::Write).ok);
    VIOMMU_CHECK_EQ(controller.mapping_count(kDomainProtected), std::size_t{2});
    expect_status(controller.attach(kEpProtected, kDomainProtected),
                   Status::Ok, "move-protected-back");
    VIOMMU_CHECK(!controller.translate(kEpProtected, 0x0, DmaAccess::Write).ok);
}

VIOMMU_TEST_CASE(cross_page_dma_translation_failure) {
    // Scenario 1: a 32-byte DMA at 0xFF0 crosses the 4 KiB page boundary into
    // an unmapped second page -> translation fault at 0x1000.
    {
        IommuController controller;
        expect_status(controller.attach(1, 1), Status::Ok, "attach");
        expect_status(controller.map(1, 0x0, 0xFFF, 0x100000,
                                     kMapFlagRead | kMapFlagWrite),
                       Status::Ok, "map-page0");

        DmaTranslation dma =
            controller.translate_dma(1, 0xFF0, 0x20, DmaAccess::Write);
        VIOMMU_CHECK(!dma.ok);
        VIOMMU_CHECK(dma.fault == FaultReason::Unmapped);
        VIOMMU_CHECK_EQ(dma.fault_address, 0x1000ULL);

        VIOMMU_CHECK(controller.translate(1, 0xFFF, DmaAccess::Read).ok);
        TranslationResult across = controller.translate(1, 0x1000, DmaAccess::Read);
        VIOMMU_CHECK(!across.ok);
        VIOMMU_CHECK(across.fault == FaultReason::Unmapped);
    }

    // Scenario 2: one two-page interval covers the crossing DMA -> a single
    // contiguous translated segment.
    {
        IommuController controller;
        expect_status(controller.attach(1, 1), Status::Ok, "attach");
        expect_status(controller.map(1, 0x0, 0x1FFF, 0x100000,
                                     kMapFlagRead | kMapFlagWrite),
                       Status::Ok, "map-two-pages");

        DmaTranslation dma =
            controller.translate_dma(1, 0xFF0, 0x20, DmaAccess::Write);
        VIOMMU_CHECK(dma.ok);
        VIOMMU_CHECK_EQ(dma.segments.size(), std::size_t{1});
        VIOMMU_CHECK_EQ(dma.segments[0].iova_start, 0xFF0ULL);
        VIOMMU_CHECK_EQ(dma.segments[0].size, 0x20ULL);
        VIOMMU_CHECK_EQ(dma.segments[0].phys_start, 0x100FF0ULL);

        DmaTranslation boundary =
            controller.translate_dma(1, 0xFFF, 0x2, DmaAccess::Read);
        VIOMMU_CHECK(boundary.ok);
        VIOMMU_CHECK_EQ(boundary.segments[0].phys_start, 0x100FFFULL);
    }

    // Scenario 3: two adjacent page mappings with distinct physical bases
    // -> the cross-page DMA is split into two scatter segments.
    {
        IommuController controller;
        expect_status(controller.attach(1, 1), Status::Ok, "attach");
        expect_status(controller.map(1, 0x0, 0xFFF, 0x100000,
                                     kMapFlagRead | kMapFlagWrite),
                       Status::Ok, "map-page-a");
        expect_status(controller.map(1, 0x1000, 0x1FFF, 0x200000,
                                     kMapFlagRead | kMapFlagWrite),
                       Status::Ok, "map-page-b");

        DmaTranslation dma =
            controller.translate_dma(1, 0xFF0, 0x20, DmaAccess::Read);
        VIOMMU_CHECK(dma.ok);
        VIOMMU_CHECK_EQ(dma.segments.size(), std::size_t{2});
        VIOMMU_CHECK_EQ(dma.segments[0].iova_start, 0xFF0ULL);
        VIOMMU_CHECK_EQ(dma.segments[0].size, 0x10ULL);
        VIOMMU_CHECK_EQ(dma.segments[0].phys_start, 0x100FF0ULL);
        VIOMMU_CHECK_EQ(dma.segments[1].iova_start, 0x1000ULL);
        VIOMMU_CHECK_EQ(dma.segments[1].size, 0x10ULL);
        VIOMMU_CHECK_EQ(dma.segments[1].phys_start, 0x200000ULL);

        std::uint64_t total = 0;
        for (const DmaSegment& segment : dma.segments) {
            total += segment.size;
        }
        VIOMMU_CHECK_EQ(total, 0x20ULL);
    }

    // Scenario 4: the second crossed page is read-only while the DMA writes
    // -> permission fault at the page boundary.
    {
        IommuController controller;
        expect_status(controller.attach(1, 1), Status::Ok, "attach");
        expect_status(controller.map(1, 0x0, 0xFFF, 0x100000,
                                     kMapFlagRead | kMapFlagWrite),
                       Status::Ok, "map-rw-page");
        expect_status(controller.map(1, 0x1000, 0x1FFF, 0x200000,
                                     kMapFlagRead),
                       Status::Ok, "map-ro-page");

        DmaTranslation write_dma =
            controller.translate_dma(1, 0xFF0, 0x20, DmaAccess::Write);
        VIOMMU_CHECK(!write_dma.ok);
        VIOMMU_CHECK(write_dma.fault == FaultReason::PermissionDenied);
        VIOMMU_CHECK_EQ(write_dma.fault_address, 0x1000ULL);

        DmaTranslation read_dma =
            controller.translate_dma(1, 0xFF0, 0x20, DmaAccess::Read);
        VIOMMU_CHECK(read_dma.ok);
        VIOMMU_CHECK_EQ(read_dma.segments.size(), std::size_t{2});
    }

    // Scenario 5: a DMA span whose endpoint wraps u64 is an overflow fault.
    {
        IommuController controller;
        expect_status(controller.attach(1, 1), Status::Ok, "attach");
        DmaTranslation overflow = controller.translate_dma(
            1, 0xFFFFFFFFFFFFF000ULL, 0x2000, DmaAccess::Read);
        VIOMMU_CHECK(!overflow.ok);
        VIOMMU_CHECK(overflow.fault == FaultReason::AddressOverflow);
    }
}

VIOMMU_TEST_CASE(wire_codec_end_to_end) {
    IommuController controller;

    // ATTACH with BYPASS through raw bytes.
    std::vector<std::uint8_t> attach = encode_attach(7, 42, kAttachFlagBypass);
    VIOMMU_CHECK_EQ(attach.size(), kWireAttachSize);
    VIOMMU_CHECK_EQ(attach[0], kRequestAttach);
    expect_status(dispatch_wire(controller, attach), Status::Ok, "wire-attach");
    VIOMMU_CHECK_EQ(controller.endpoint_domain(7), std::uint32_t{42});
    VIOMMU_CHECK(controller.domain(42)->bypass);

    // MAP through raw bytes with READ|WRITE|MMIO.
    std::vector<std::uint8_t> map = encode_map(
        42, 0x1000, 0x1FFF, 0x00000000000BA000ULL,
        kMapFlagRead | kMapFlagWrite | kMapFlagMmio);
    VIOMMU_CHECK_EQ(map.size(), kWireMapSize);
    expect_status(dispatch_wire(controller, map), Status::Ok, "wire-map");
    const std::vector<Mapping> mappings = controller.mappings(42);
    VIOMMU_CHECK_EQ(mappings.size(), std::size_t{1});
    VIOMMU_CHECK_EQ(mappings[0].virt_start, 0x1000ULL);
    VIOMMU_CHECK_EQ(mappings[0].virt_end, 0x1FFFULL);
    VIOMMU_CHECK_EQ(mappings[0].phys_start, 0xBA000ULL);
    VIOMMU_CHECK_EQ(mappings[0].flags,
                    (kMapFlagRead | kMapFlagWrite | kMapFlagMmio));

    // The kernel driven by wire requests translates correctly.
    TranslationResult translated =
        controller.translate(7, 0x1234, DmaAccess::Write);
    // Endpoint 7 is on the bypass domain 42: identity, no mapping lookup.
    VIOMMU_CHECK(translated.ok);
    VIOMMU_CHECK_EQ(translated.phys, 0x1234ULL);

    // Drive a protected endpoint over the wire for a non-bypass path.
    expect_status(dispatch_wire(controller, encode_attach(8, 43, 0)),
                   Status::Ok, "wire-attach-protected");
    expect_status(dispatch_wire(controller,
                                encode_map(43, 0x0, 0xFFF, 0x100000,
                                           kMapFlagRead | kMapFlagWrite)),
                   Status::Ok, "wire-map-protected");
    TranslationResult dma = controller.translate(8, 0x100, DmaAccess::Write);
    VIOMMU_CHECK(dma.ok);
    VIOMMU_CHECK_EQ(dma.phys, 0x100100ULL);

    // UNMAP whole segment through the wire.
    expect_status(dispatch_wire(controller, encode_unmap(43, 0x0, 0xFFF)),
                   Status::Ok, "wire-unmap");
    VIOMMU_CHECK_EQ(controller.mapping_count(43), std::size_t{0});

    // Partial UNMAP over the wire returns the spec RANGE status byte.
    expect_status(dispatch_wire(controller,
                                encode_map(43, 0x0, 0x1FFF, 0x200000,
                                           kMapFlagRead | kMapFlagWrite)),
                   Status::Ok, "wire-map-2pages");
    const std::vector<std::uint8_t> partial = encode_unmap(43, 0x1000, 0x1FFF);
    const Status partial_status = dispatch_wire(controller, partial);
    VIOMMU_CHECK(partial_status == Status::Range);
    VIOMMU_CHECK_EQ(status_code(partial_status), VIRTIO_IOMMU_S_RANGE);
    VIOMMU_CHECK_EQ(controller.mapping_count(43), std::size_t{1});

    // DETACH through the wire.
    expect_status(dispatch_wire(controller, encode_detach(8, 43)),
                   Status::Ok, "wire-detach");
    VIOMMU_CHECK_EQ(controller.endpoint_domain(8), kNoDomain);

    // SYNC is accepted.
    expect_status(dispatch_wire(controller, encode_sync()), Status::Ok, "wire-sync");

    // Malformed and unknown requests.
    std::vector<std::uint8_t> truncated = encode_attach(1, 1, 0);
    truncated.resize(5);
    VIOMMU_CHECK(dispatch_wire(controller, truncated) == Status::Invalid);

    std::vector<std::uint8_t> unknown_type(kWireAttachSize, 0);
    unknown_type[0] = 0x77;
    VIOMMU_CHECK(dispatch_wire(controller, unknown_type) == Status::Invalid);

    // Unknown map flag bits reach the controller and yield INVAL.
    std::vector<std::uint8_t> bad_flags =
        encode_map(42, 0x0, 0xFFF, 0x100000, 0x10u);
    VIOMMU_CHECK(dispatch_wire(controller, bad_flags) == Status::Invalid);

    // Null/empty buffers are rejected.
    VIOMMU_CHECK(dispatch_wire(controller, nullptr, 0) == Status::Invalid);

    // Response tail encoding follows the wire layout.
    const std::vector<std::uint8_t> response = encode_response(Status::Range);
    VIOMMU_CHECK_EQ(response.size(), kWireResponseSize);
    VIOMMU_CHECK_EQ(response[0], 0u);
    VIOMMU_CHECK_EQ(response[1], 0u);
    VIOMMU_CHECK_EQ(response[2], 0u);
    VIOMMU_CHECK_EQ(response[3], VIRTIO_IOMMU_S_RANGE);
}

int main() {
    return viommu_test::run_all();
}
