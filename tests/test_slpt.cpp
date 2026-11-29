#include "vtd/slpt.h"

#include <array>
#include <cstdint>
#include <iostream>

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                     \
            std::cerr << __FILE__ << ':' << __LINE__                            \
                      << ": CHECK failed: " #condition "\n";                   \
            return false;                                                      \
        }                                                                      \
    } while (false)

bool test_entry_encoding_and_validation() {
    using namespace vtd;

    Slpt slpt;
    CHECK(slpt.initialization_status() == Status::Ok);

    const std::uint64_t hpa = 0x0000000012345000ULL;
    const std::uint64_t entry =
        Slpt::encode_leaf(hpa, Permissions::read_write(), false);
    CHECK((entry & kEntryRead) != 0U);
    CHECK((entry & kEntryWrite) != 0U);
    CHECK((entry & kEntryPageSize) == 0U);
    CHECK(Slpt::entry_physical_address(entry) == hpa);

    EntryFields fields;
    CHECK(slpt.validate_entry(entry, PageLevel::Pt, &fields) == Status::Ok);
    CHECK(fields.present);
    CHECK(!fields.large_page);
    CHECK(fields.physical_address == hpa);
    CHECK(fields.permissions == Permissions::read_write());

    const std::uint64_t reserved = entry | (1ULL << 52U);
    CHECK(slpt.validate_entry(reserved, PageLevel::Pt, &fields) ==
          Status::ReservedBits);
    CHECK(fields.reserved_bits == (1ULL << 52U));

    const std::uint64_t write_only = hpa | kEntryWrite;
    CHECK(slpt.validate_entry(write_only, PageLevel::Pt, &fields) ==
          Status::WriteWithoutRead);

    const std::uint64_t ps_at_pt = entry | kEntryPageSize;
    CHECK(slpt.validate_entry(ps_at_pt, PageLevel::Pt) ==
          Status::InvalidPageSize);

    const std::uint64_t out_of_range =
        Slpt::encode_leaf(1ULL << 48U, Permissions::read_only(), false);
    CHECK(slpt.validate_entry(out_of_range, PageLevel::Pt) ==
          Status::AddressOutOfRange);
    CHECK(slpt.validate_entry(1ULL << 48U, PageLevel::Pt) ==
          Status::AddressOutOfRange);

    const std::uint64_t misaligned_large =
        Slpt::encode_leaf(kPage2M + kPage4K, Permissions::read_only(), true);
    CHECK(slpt.validate_entry(misaligned_large, PageLevel::Pd) ==
          Status::Misaligned);

    const std::uint64_t little_value = 0x1122334455667788ULL;
    const auto bytes = vtd::encode_entry_le(little_value);
    CHECK(bytes[0] == 0x88U);
    CHECK(bytes[1] == 0x77U);
    CHECK(bytes[7] == 0x11U);
    CHECK(vtd::decode_entry_le(bytes) == little_value);

    Config write_only_config;
    write_only_config.allow_write_only = true;
    Slpt write_only_slpt(write_only_config);
    CHECK(write_only_slpt.validate_entry(hpa | kEntryWrite, PageLevel::Pt) ==
          Status::Ok);
    CHECK(write_only_slpt.map(0x1000ULL, hpa, kPage4K,
                              Permissions(false, true, false)) ==
          Status::Ok);
    Translation write =
        write_only_slpt.translate(0x1000ULL, AccessType::Write, 1U);
    CHECK(write.status == Status::Ok);
    CHECK(write.hpa == hpa);
    Translation read =
        write_only_slpt.translate(0x1000ULL, AccessType::Read, 1U);
    CHECK(read.status == Status::PermissionDenied);
    CHECK(read.fault == DmaFault::ReadNotAllowed);
    return true;
}

bool test_2m_split_unmap_and_neighbor_preservation() {
    using namespace vtd;

    Slpt slpt;
    const std::uint64_t iova = 0x200000ULL;
    const std::uint64_t hpa = 0x40000000ULL;
    CHECK(slpt.map(iova, hpa, kPage2M, Permissions::read_write()) ==
          Status::Ok);
    CHECK(slpt.validate_page_tables() == Status::Ok);

    MappingInfo info;
    CHECK(slpt.query(iova, info) == Status::Ok);
    CHECK(info.present);
    CHECK(info.page_size == kPage2M);
    CHECK(info.hpa_base == hpa);

    const std::uint64_t target = iova + 0x1000ULL;
    CHECK(slpt.unmap(target, kPage4K) == Status::Ok);
    CHECK(slpt.validate_page_tables() == Status::Ok);
    CHECK(slpt.query(target, info) == Status::NotMapped);
    CHECK(!info.present);

    CHECK(slpt.query(iova, info) == Status::Ok);
    CHECK(info.present);
    CHECK(info.page_size == kPage4K);
    CHECK(info.hpa_base == hpa);
    CHECK(info.permissions == Permissions::read_write());

    CHECK(slpt.query(target + kPage4K, info) == Status::Ok);
    CHECK(info.present);
    CHECK(info.hpa_base == hpa + 0x2000ULL);
    CHECK(info.permissions == Permissions::read_write());

    CHECK(slpt.query(iova + kPage2M - kPage4K, info) == Status::Ok);
    CHECK(info.present);
    CHECK(info.hpa_base == hpa + kPage2M - kPage4K);
    CHECK(info.permissions == Permissions::read_write());
    return true;
}

bool test_2m_split_protect_and_translation_fault() {
    using namespace vtd;

    Slpt slpt;
    const std::uint64_t iova = 0x800000ULL;
    const std::uint64_t hpa = 0x50000000ULL;
    CHECK(slpt.map(iova, hpa, kPage2M, Permissions::read_write()) ==
          Status::Ok);

    const std::uint64_t target = iova + 0x34000ULL;
    CHECK(slpt.protect(target, kPage4K, Permissions::read_only()) ==
          Status::Ok);
    CHECK(slpt.validate_page_tables() == Status::Ok);

    MappingInfo info;
    CHECK(slpt.query(target, info) == Status::Ok);
    CHECK(info.present);
    CHECK(info.page_size == kPage4K);
    CHECK(info.hpa_base == hpa + 0x34000ULL);
    CHECK(info.permissions == Permissions::read_only());

    CHECK(slpt.query(target - kPage4K, info) == Status::Ok);
    CHECK(info.present);
    CHECK(info.permissions == Permissions::read_write());
    CHECK(slpt.query(target + kPage4K, info) == Status::Ok);
    CHECK(info.present);
    CHECK(info.permissions == Permissions::read_write());

    Translation read_result = slpt.translate(target, AccessType::Read, 1U);
    CHECK(read_result.status == Status::Ok);
    CHECK(read_result.hpa == hpa + 0x34000ULL);

    Translation write_result =
        slpt.translate(target, AccessType::Write, 1U);
    CHECK(write_result.status == Status::PermissionDenied);
    CHECK(write_result.fault == DmaFault::WriteNotAllowed);
    CHECK(write_result.fault_iova == target);
    CHECK(write_result.fault_hpa == hpa + 0x34000ULL);
    CHECK(write_result.fault_page_size == kPage4K);

    // The access starts in a writable page and fails precisely on the
    // read-only page.
    Translation cross = slpt.translate(target - 1ULL, AccessType::Write,
                                       3U);
    CHECK(cross.status == Status::PermissionDenied);
    CHECK(cross.fault == DmaFault::WriteNotAllowed);
    CHECK(cross.fault_iova == target);
    CHECK(cross.translated_length == 1U);

    Translation adjacent =
        slpt.translate(target + kPage4K, AccessType::Write, 1U);
    CHECK(adjacent.status == Status::Ok);
    return true;
}

bool test_1g_partial_split() {
    using namespace vtd;

    Slpt slpt;
    const std::uint64_t iova = 0x40000000ULL;
    const std::uint64_t hpa = 0x80000000ULL;
    CHECK(slpt.map(iova, hpa, kPage1G, Permissions::read_write()) ==
          Status::Ok);

    MappingInfo info;
    CHECK(slpt.query(iova, info) == Status::Ok);
    CHECK(info.page_size == kPage1G);
    CHECK(info.hpa_base == hpa);

    const std::uint64_t removed = iova + 0x123000ULL;
    CHECK(slpt.unmap(removed, kPage4K) == Status::Ok);
    CHECK(slpt.query(removed, info) == Status::NotMapped);

    CHECK(slpt.query(iova, info) == Status::Ok);
    CHECK(info.present);
    CHECK(info.page_size == kPage4K);
    CHECK(info.hpa_base == hpa);
    CHECK(slpt.query(iova + kPage2M, info) == Status::Ok);
    CHECK(info.page_size == kPage2M);
    CHECK(info.hpa_base == hpa + kPage2M);

    CHECK(slpt.query(removed - kPage4K, info) == Status::Ok);
    CHECK(info.present);
    CHECK(info.page_size == kPage4K);
    CHECK(info.hpa_base == hpa + 0x122000ULL);

    CHECK(slpt.query(removed + kPage4K, info) == Status::Ok);
    CHECK(info.present);
    CHECK(info.page_size == kPage4K);
    CHECK(info.hpa_base == hpa + 0x124000ULL);

    CHECK(slpt.query(iova + kPage1G - kPage4K, info) == Status::Ok);
    CHECK(info.present);
    CHECK(info.page_size == kPage2M);
    CHECK(info.hpa_base == hpa + kPage1G - kPage2M);

    const std::uint64_t read_only = iova + 0x456000ULL;
    CHECK(slpt.protect(read_only, kPage4K, Permissions::read_only()) ==
          Status::Ok);
    CHECK(slpt.query(read_only, info) == Status::Ok);
    CHECK(info.permissions == Permissions::read_only());
    CHECK(slpt.query(read_only - kPage4K, info) == Status::Ok);
    CHECK(info.permissions == Permissions::read_write());
    CHECK(slpt.query(read_only + kPage4K, info) == Status::Ok);
    CHECK(info.permissions == Permissions::read_write());
    CHECK(slpt.validate_page_tables() == Status::Ok);

    Translation denied =
        slpt.translate(read_only, AccessType::Write, 1U);
    CHECK(denied.status == Status::PermissionDenied);
    CHECK(denied.fault_iova == read_only);
    return true;
}

bool test_auto_merge() {
    using namespace vtd;

    Slpt slpt;
    const std::uint64_t iova_base = 0x10000000ULL;
    const std::uint64_t hpa_base = 0x30000000ULL;
    for (std::uint64_t page = 0U; page < kEntriesPerTable; ++page) {
        CHECK(slpt.map(iova_base + page * kPage4K,
                       hpa_base + page * kPage4K, kPage4K,
                       Permissions::read_write()) == Status::Ok);
    }
    MappingInfo info;
    CHECK(slpt.query(iova_base, info) == Status::Ok);
    CHECK(info.page_size == kPage2M);
    CHECK(info.hpa_base == hpa_base);

    const std::uint64_t iova_1g = 0x80000000ULL;
    const std::uint64_t hpa_1g = 0x100000000ULL;
    for (std::uint64_t page = 0U; page < kEntriesPerTable; ++page) {
        CHECK(slpt.map(iova_1g + page * kPage2M,
                       hpa_1g + page * kPage2M, kPage2M,
                       Permissions::read_write()) == Status::Ok);
    }
    CHECK(slpt.query(iova_1g, info) == Status::Ok);
    CHECK(info.page_size == kPage1G);
    CHECK(info.hpa_base == hpa_1g);
    CHECK(slpt.validate_page_tables() == Status::Ok);
    return true;
}

bool test_mixed_boundary_operations() {
    using namespace vtd;

    Slpt slpt;
    const std::uint64_t iova = 0x2000000ULL;
    const std::uint64_t hpa = 0x30000000ULL;
    CHECK(slpt.map(iova, hpa, 2ULL * kPage2M,
                   Permissions::read_write()) == Status::Ok);

    MappingInfo info;
    CHECK(slpt.query(iova, info) == Status::Ok);
    CHECK(info.page_size == kPage2M);
    CHECK(slpt.query(iova + kPage2M, info) == Status::Ok);
    CHECK(info.page_size == kPage2M);

    const std::uint64_t boundary = iova + kPage2M;
    CHECK(slpt.protect(boundary - kPage4K, 2ULL * kPage4K,
                       Permissions::read_only()) == Status::Ok);
    CHECK(slpt.query(boundary - kPage4K, info) == Status::Ok);
    CHECK(info.page_size == kPage4K);
    CHECK(info.permissions == Permissions::read_only());
    CHECK(slpt.query(boundary, info) == Status::Ok);
    CHECK(info.page_size == kPage4K);
    CHECK(info.permissions == Permissions::read_only());
    CHECK(slpt.query(boundary - 2ULL * kPage4K, info) == Status::Ok);
    CHECK(info.permissions == Permissions::read_write());
    CHECK(slpt.query(boundary + kPage4K, info) == Status::Ok);
    CHECK(info.permissions == Permissions::read_write());

    Translation read =
        slpt.translate(boundary - kPage4K, AccessType::Read,
                       2ULL * kPage4K);
    CHECK(read.status == Status::Ok);
    CHECK(read.hpa == hpa + kPage2M - kPage4K);

    Translation write =
        slpt.translate(boundary - kPage4K, AccessType::Write,
                       2ULL * kPage4K);
    CHECK(write.status == Status::PermissionDenied);
    CHECK(write.fault_iova == boundary - kPage4K);

    CHECK(slpt.unmap(boundary - kPage4K, 2ULL * kPage4K) == Status::Ok);
    CHECK(slpt.query(boundary - kPage4K, info) == Status::NotMapped);
    CHECK(slpt.query(boundary, info) == Status::NotMapped);
    CHECK(slpt.query(boundary - 2ULL * kPage4K, info) == Status::Ok);
    CHECK(info.present);
    CHECK(slpt.query(boundary + kPage4K, info) == Status::Ok);
    CHECK(info.present);
    CHECK(slpt.validate_page_tables() == Status::Ok);
    return true;
}

bool test_overlap_and_argument_validation() {
    using namespace vtd;

    Slpt slpt;
    const std::uint64_t iova = 0x20000000ULL;
    const std::uint64_t hpa = 0x60000000ULL;
    CHECK(slpt.map(iova, hpa, kPage2M, Permissions::read_write()) ==
          Status::Ok);

    CHECK(slpt.map(iova + kPage4K, hpa + 0x800000ULL, kPage4K,
                   Permissions::read_only()) == Status::Overlap);
    CHECK(slpt.map(iova + kPage4K, hpa + 0x800000ULL, kPage2M,
                   Permissions::read_only()) == Status::Overlap);
    CHECK(slpt.map(iova + kPage2M, hpa + kPage2M, kPage2M,
                   Permissions::read_write()) == Status::Ok);

    CHECK(slpt.map(iova + kPage2M * 2ULL, hpa + kPage2M * 2ULL,
                   kPage4K + 1ULL, Permissions::read_write()) ==
          Status::Misaligned);
    CHECK(slpt.map(iova + kPage2M * 2ULL + 1ULL,
                   hpa + kPage2M * 2ULL, kPage4K,
                   Permissions::read_write()) == Status::Misaligned);
    CHECK(slpt.map(iova + kPage2M * 2ULL, hpa + kPage2M * 2ULL, 0ULL,
                   Permissions::read_write()) == Status::InvalidArgument);
    CHECK(slpt.map(iova + kPage2M * 2ULL,
                   1ULL << 48U, kPage4K,
                   Permissions::read_write()) == Status::AddressOutOfRange);
    CHECK(slpt.map(iova + kPage2M * 2ULL, hpa + kPage2M * 2ULL, kPage4K,
                   Permissions(false, true, false)) ==
          Status::WriteWithoutRead);
    CHECK(slpt.map(iova + kPage2M * 2ULL, hpa + kPage2M * 2ULL, kPage4K,
                   Permissions(false, false, false)) ==
          Status::InvalidPermissions);
    CHECK(slpt.unmap(iova + 0x400000ULL, kPage4K) == Status::NotMapped);
    CHECK(slpt.protect(iova + 0x400000ULL, kPage4K,
                       Permissions::read_only()) == Status::NotMapped);
    return true;
}

bool test_translation_across_pages() {
    using namespace vtd;

    Slpt contiguity;
    CHECK(contiguity.map(0x10000000ULL, 0x20000000ULL, 2ULL * kPage4K,
                         Permissions::read_write()) == Status::Ok);
    Translation contiguous =
        contiguity.translate(0x10000000ULL, AccessType::Write,
                             2ULL * kPage4K);
    CHECK(contiguous.status == Status::Ok);
    CHECK(contiguous.hpa == 0x20000000ULL);
    CHECK(contiguous.translated_length == 2ULL * kPage4K);

    Slpt discontinuous;
    CHECK(discontinuous.map(0x10000000ULL, 0x20000000ULL, kPage4K,
                            Permissions::read_write()) == Status::Ok);
    CHECK(discontinuous.map(0x10001000ULL, 0x20002000ULL, kPage4K,
                            Permissions::read_write()) == Status::Ok);
    Translation split = discontinuous.translate(
        0x10000000ULL, AccessType::Read, 2ULL * kPage4K);
    CHECK(split.status == Status::Discontinuous);
    CHECK(split.fault == DmaFault::Discontinuous);
    CHECK(split.fault_iova == 0x10001000ULL);
    CHECK(split.fault_hpa == 0x20002000ULL);

    Slpt missing;
    CHECK(missing.map(0x10000000ULL, 0x20000000ULL, kPage4K,
                      Permissions::read_only()) == Status::Ok);
    Translation not_present =
        missing.translate(0x10000FF8ULL, AccessType::Read, 16U);
    CHECK(not_present.status == Status::NotMapped);
    CHECK(not_present.fault == DmaFault::NotPresent);
    CHECK(not_present.fault_iova == 0x10001000ULL);

    Translation illegal =
        missing.translate(0U, AccessType::Read, 0U);
    CHECK(illegal.status == Status::InvalidArgument);
    CHECK(illegal.fault == DmaFault::InvalidRequest);
    return true;
}

bool test_iotlb_queue_and_deferred_release() {
    using namespace vtd;

    Slpt slpt;
    const std::uint64_t iova = 0x30000000ULL;
    const std::uint64_t hpa = 0x70000000ULL;
    CHECK(slpt.map(iova, hpa, kPage2M, Permissions::read_write()) ==
          Status::Ok);

    // Force a 4 KiB table to exist so it can later be reclaimed.
    CHECK(slpt.protect(iova + 0x5000ULL, kPage4K,
                       Permissions::read_only()) == Status::Ok);
    MappingInfo split_info;
    CHECK(slpt.query(iova + 0x4000ULL, split_info) == Status::Ok);
    CHECK(split_info.page_size == kPage4K);

    const PagePoolStats before_unmap = slpt.page_pool_stats();
    CHECK(before_unmap.live_page_tables >= 3U);

    CHECK(slpt.unmap(iova, kPage2M) == Status::Ok);
    const PagePoolStats pending = slpt.page_pool_stats();
    CHECK(pending.pending_free_frames >= 1U);
    CHECK(pending.free_frames == 0U);
    CHECK(pending.pending_data_release_bytes == kPage2M);
    CHECK(pending.pending_data_release_pages == kPage2M / kPage4K);
    CHECK(pending.completed_data_release_bytes == 0U);
    CHECK(pending.completed_data_release_pages == 0U);
    CHECK(slpt.last_inv_wait_sequence() != 0U);
    CHECK(!slpt.inv_wait_completed(slpt.last_inv_wait_sequence()));

    CHECK(slpt.process_invalidation_queue() == Status::Ok);
    const PagePoolStats still_pending = slpt.page_pool_stats();
    CHECK(still_pending.pending_free_frames >= 1U);
    CHECK(still_pending.free_frames == 0U);
    CHECK(still_pending.completed_data_release_bytes == 0U);

    const std::uint64_t wait_sequence = slpt.last_inv_wait_sequence();
    CHECK(slpt.complete_inv_wait(wait_sequence) == Status::Ok);
    CHECK(slpt.inv_wait_completed(wait_sequence));
    const PagePoolStats completed = slpt.page_pool_stats();
    CHECK(completed.pending_free_frames == 0U);
    CHECK(completed.free_frames >= 1U);
    CHECK(completed.completed_data_release_bytes == kPage2M);
    CHECK(completed.completed_data_release_pages == kPage2M / kPage4K);
    const std::vector<ReleasedHpaRange> released =
        slpt.take_released_data_ranges();
    std::uint64_t released_bytes = 0U;
    for (const ReleasedHpaRange& range : released) {
        released_bytes += range.size;
    }
    CHECK(released_bytes == kPage2M);
    CHECK(!released.empty());
    CHECK(released.front().hpa == hpa);
    CHECK(slpt.take_released_data_ranges().empty());

    // A page-selective invalidation removes only overlapping cache entries.
    CHECK(slpt.map(0x50000000ULL, 0x90000000ULL, kPage4K,
                   Permissions::read_write()) == Status::Ok);
    CHECK(slpt.map(0x50010000ULL, 0x90010000ULL, kPage4K,
                   Permissions::read_write()) == Status::Ok);
    slpt.clear_iotlb();
    CHECK(slpt.translate(0x50000000ULL, AccessType::Read, 1U).status ==
          Status::Ok);
    CHECK(slpt.translate(0x50000000ULL, AccessType::Read, 1U).status ==
          Status::Ok);
    CHECK(slpt.translate(0x50010000ULL, AccessType::Read, 1U).status ==
          Status::Ok);
    CHECK(slpt.iotlb_size() == 2U);

    const std::uint64_t invalidation =
        slpt.queue_page_invalidation(0x50000000ULL, kPage4K);
    CHECK(invalidation != 0U);
    CHECK(slpt.pending_invalidation_count() >= 1U);
    CHECK(slpt.process_invalidation_queue() == Status::Ok);
    CHECK(slpt.iotlb_size() == 1U);

    CHECK(slpt.queue_domain_invalidation() != 0U);
    CHECK(slpt.process_invalidation_queue() == Status::Ok);
    CHECK(slpt.iotlb_size() == 0U);
    CHECK(slpt.iotlb_stats().hits >= 1U);
    CHECK(slpt.iotlb_stats().invalidations >= 1U);
    return true;
}

bool test_stale_cache_boundary_and_fence_helper() {
    using namespace vtd;

    Config config;
    config.invalidate_iotlb_on_update = false;
    Slpt slpt(config);
    CHECK(slpt.map(0x60000000ULL, 0xA0000000ULL, kPage4K,
                   Permissions::read_write()) == Status::Ok);
    CHECK(slpt.translate(0x60000000ULL, AccessType::Read, 1U).status ==
          Status::Ok);
    CHECK(slpt.iotlb_size() == 1U);

    CHECK(slpt.unmap(0x60000000ULL, kPage4K) == Status::Ok);
    CHECK(slpt.translate(0x60000000ULL, AccessType::Read, 1U).status ==
          Status::Ok);
    CHECK(slpt.iotlb_size() == 1U);

    CHECK(slpt.process_invalidation_queue() == Status::Ok);
    CHECK(slpt.iotlb_size() == 0U);
    Translation after = slpt.translate(0x60000000ULL, AccessType::Read, 1U);
    CHECK(after.status == Status::NotMapped);

    CHECK(slpt.fence_invalidations() == Status::Ok);
    CHECK(slpt.page_pool_stats().completed_data_release_bytes >= kPage4K);
    return true;
}

}  // namespace

int main() {
    struct Test {
        const char* name;
        bool (*function)();
    };
    const std::array<Test, 9> tests{{
        {"entry_encoding_and_validation",
         test_entry_encoding_and_validation},
        {"2m_split_unmap", test_2m_split_unmap_and_neighbor_preservation},
        {"2m_split_protect", test_2m_split_protect_and_translation_fault},
        {"1g_partial_split", test_1g_partial_split},
        {"auto_merge", test_auto_merge},
        {"mixed_boundary_operations", test_mixed_boundary_operations},
        {"overlap_and_validation", test_overlap_and_argument_validation},
        {"translation_across_pages", test_translation_across_pages},
        {"iotlb_and_deferred_release",
         test_iotlb_queue_and_deferred_release},
    }};

    std::size_t failures = 0U;
    for (const Test& test : tests) {
        if (test.function()) {
            std::cout << "PASS " << test.name << '\n';
        } else {
            std::cerr << "FAIL " << test.name << '\n';
            ++failures;
        }
    }

    if (!test_stale_cache_boundary_and_fence_helper()) {
        std::cerr << "FAIL stale_cache_boundary_and_fence_helper\n";
        ++failures;
    } else {
        std::cout << "PASS stale_cache_boundary_and_fence_helper\n";
    }

    if (failures != 0U) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "all tests passed\n";
    return 0;
}
