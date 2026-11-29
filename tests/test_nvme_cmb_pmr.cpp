#include "nvme_cmb_pmr.hpp"

#include <cstdint>
#include <iostream>
#include <limits>

namespace {

int failures = 0;
int checks = 0;

#define CHECK(expression)                                                        \
    do {                                                                         \
        ++checks;                                                                \
        if (!(expression)) {                                                     \
            ++failures;                                                          \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << ": "          \
                      << #expression << '\n';                                    \
        }                                                                        \
    } while (false)

constexpr std::uint32_t bit(unsigned index) noexcept {
    return std::uint32_t{1U} << index;
}

constexpr std::uint32_t all_cmb_permissions() noexcept {
    return bit(0U) | bit(1U) | bit(2U) | bit(3U) | bit(4U);
}

nvme::CmbConfig make_cmb_config(std::uint32_t permissions, std::uint8_t szu,
                                std::uint32_t size_units,
                                std::uint32_t offset_4k = 0U,
                                std::uint32_t location_flags = 0U,
                                std::uint64_t host_base = 0x100000000ULL,
                                bool cre = true, bool space_enable = true) {
    const std::uint32_t cmbloc =
        (offset_4k << 12U) | location_flags | std::uint32_t{2U};
    const std::uint32_t cmbsz =
        permissions | (static_cast<std::uint32_t>(szu) << 8U) |
        (size_units << 12U);
    const std::uint64_t cmbmsc =
        (cre ? std::uint64_t{1U} : std::uint64_t{0U}) |
        (space_enable ? std::uint64_t{2U} : std::uint64_t{0U}) |
        (host_base & ~std::uint64_t{0xFFFU});
    return nvme::CmbConfig::from_registers(cmbloc, cmbsz, cmbmsc);
}

nvme::PmrConfig make_pmr_config(bool rds = true, bool wds = true,
                                std::uint64_t region_bytes = 16U * 1024U,
                                std::uint32_t status_raw = 0U,
                                std::uint8_t ebs_code = 0U,
                                std::uint32_t ebs_base = 0U) {
    const std::uint32_t cap_raw =
        (rds ? bit(3U) : 0U) | (wds ? bit(4U) : 0U);
    const std::uint32_t ebs_raw =
        static_cast<std::uint32_t>(ebs_code) | (ebs_base << 8U);
    return nvme::PmrConfig{nvme::PmrCap::decode(cap_raw),
                           nvme::PmrEbs::decode(ebs_raw),
                           nvme::PmrSts::decode(status_raw), region_bytes};
}

void enable_pmr(nvme::PmrRegion& region) {
    CHECK(region.begin_enable() == nvme::PmrError::None);
    CHECK(region.state() == nvme::PmrState::Enabling);
    CHECK(region.complete_enable() == nvme::PmrError::None);
    CHECK(region.state() == nvme::PmrState::Enabled);
}

void test_cmbloc_decode() {
    const std::uint32_t raw =
        (0xABCDEU << 12U) | bit(3U) | bit(4U) | bit(5U) | bit(6U) |
        bit(7U) | bit(8U) | 5U;
    const nvme::CmbLoc location = nvme::CmbLoc::decode(raw);
    CHECK(location.bir == 5);
    CHECK(location.cqmms);
    CHECK(location.cqpds);
    CHECK(location.cdpmls);
    CHECK(location.cdpcils);
    CHECK(location.cdmmms);
    CHECK(location.cqda);
    CHECK(location.offset_4k == 0xABCDEU);
    CHECK(location.offset_bytes == std::uint64_t{0xABCDEU} * 4096U);
    CHECK(location.valid());

    for (std::uint32_t bir = 0U; bir < 8U; ++bir) {
        const bool expected = bir == 0U || (bir >= 2U && bir <= 5U);
        CHECK(nvme::CmbLoc::decode(bir).valid() == expected);
    }

    CHECK(!nvme::CmbLoc::decode(bit(9U) | 2U).valid());
    CHECK(!nvme::CmbLoc::decode(bit(10U) | 2U).valid());
    CHECK(nvme::CmbLoc::decode(0xFFFFF005U).offset_4k == 0xFFFFFU);
    CHECK(nvme::CmbLoc::decode(0U).valid());
}

void test_cmbsz_decode() {
    const nvme::CmbSz permissions =
        nvme::CmbSz::decode(0x000001FFU & 0x1FU);
    CHECK(permissions.sqs);
    CHECK(permissions.cqs);
    CHECK(permissions.lists);
    CHECK(permissions.rds);
    CHECK(permissions.wds);

    for (std::uint8_t code = 0U; code <= 6U; ++code) {
        const std::uint32_t raw =
            (static_cast<std::uint32_t>(code) << 8U) | (1U << 12U);
        const nvme::CmbSz size = nvme::CmbSz::decode(raw);
        const unsigned shift = 12U + 4U * static_cast<unsigned>(code);
        const std::uint64_t expected = std::uint64_t{1U} << shift;
        CHECK(size.valid_encoding());
        CHECK(size.present());
        CHECK(size.unit_bytes == expected);
        CHECK(size.total_bytes == expected);
    }

    const nvme::CmbSz reserved_unit =
        nvme::CmbSz::decode((7U << 8U) | (1U << 12U));
    CHECK(!reserved_unit.valid_encoding());
    CHECK(!reserved_unit.present());
    CHECK(!nvme::CmbSz::decode(bit(5U)).valid_encoding());
    CHECK(!nvme::CmbSz::decode(bit(6U)).valid_encoding());
    CHECK(!nvme::CmbSz::decode(bit(7U)).valid_encoding());
    CHECK(!nvme::CmbSz::decode(0U).present());

    const nvme::CmbSz maximum =
        nvme::CmbSz::decode((0xFFFFFU << 12U) | (6U << 8U));
    CHECK(maximum.present());
    CHECK(maximum.total_bytes ==
          std::uint64_t{0xFFFFFU} * (std::uint64_t{1U} << 36U));
    CHECK(maximum.total_bytes ==
          (std::uint64_t{1U} << 56U) - (std::uint64_t{1U} << 36U));
}

void test_memory_space_control() {
    const std::uint64_t cba = 0x123456789ABC000ULL;
    const nvme::MemorySpaceControl control =
        nvme::MemorySpaceControl::decode(cba | 3U);
    CHECK(control.cre);
    CHECK(control.space_enable);
    CHECK(control.dual_enabled());
    CHECK(control.controller_base_address == cba);
    CHECK(control.valid());

    CHECK(!nvme::MemorySpaceControl::decode(1U).dual_enabled());
    CHECK(!nvme::MemorySpaceControl::decode(2U).dual_enabled());
    CHECK(!nvme::MemorySpaceControl::decode(0U).dual_enabled());
    CHECK(!nvme::MemorySpaceControl::decode(bit(2U) | 3U).valid());
    CHECK(nvme::MemorySpaceControl::decode(3U).valid());
}

void test_cmb_dual_enable_gate() {
    const nvme::CmbConfig enabled_config =
        make_cmb_config(all_cmb_permissions(), 0U, 4U);
    nvme::CmbAllocator enabled_allocator(enabled_config);
    const auto allocation =
        enabled_allocator.allocate(nvme::CMB_SQ, nvme::kPageSize);
    CHECK(allocation.ok());
    CHECK(enabled_allocator.enabled());
    CHECK(allocation.allocation.bar_offset == 0U);
    CHECK(allocation.allocation.host_address == 0x100000000ULL);

    const nvme::CmbConfig cre_only =
        make_cmb_config(all_cmb_permissions(), 0U, 4U, 0U, 0U,
                        0x100000000ULL, true, false);
    nvme::CmbAllocator cre_only_allocator(cre_only);
    const auto cre_only_result =
        cre_only_allocator.allocate(nvme::CMB_WRITE_DATA, nvme::kPageSize);
    CHECK(cre_only_result.error == nvme::CmbError::Disabled);
    CHECK(cre_only_result.host_fallback);

    const nvme::CmbConfig cmse_only =
        make_cmb_config(all_cmb_permissions(), 0U, 4U, 0U, 0U,
                        0x100000000ULL, false, true);
    nvme::CmbAllocator cmse_only_allocator(cmse_only);
    CHECK(cmse_only_allocator.allocate(nvme::CMB_WRITE_DATA, nvme::kPageSize)
              .error == nvme::CmbError::Disabled);

    const nvme::CmbConfig disabled_and_invalid =
        make_cmb_config(0U, 7U, 0U, 0U, 0U, 0U, false, false);
    nvme::CmbAllocator invalid_allocator(disabled_and_invalid);
    CHECK(!invalid_allocator.enabled());
    CHECK(invalid_allocator.configuration_error() == nvme::CmbError::Disabled);
    CHECK(invalid_allocator.allocate(nvme::CMB_READ_DATA, nvme::kPageSize)
              .error == nvme::CmbError::Disabled);

    nvme::CmbConfig empty_size = enabled_config;
    empty_size.location = nvme::CmbLoc::decode(2U);
    empty_size.size = nvme::CmbSz::decode(all_cmb_permissions());
    nvme::CmbAllocator empty_allocator(empty_size);
    CHECK(empty_allocator.enabled());
    CHECK(empty_allocator.allocate(nvme::CMB_SQ, nvme::kPageSize).error ==
          nvme::CmbError::InvalidCapabilities);

    nvme::CmbConfig bad_msc = enabled_config;
    bad_msc.space = nvme::MemorySpaceControl::decode(
        (0x100000000ULL & ~std::uint64_t{0xFFFU}) | bit(2U) | 3U);
    nvme::CmbAllocator bad_msc_allocator(bad_msc);
    CHECK(bad_msc_allocator.allocate(nvme::CMB_SQ, nvme::kPageSize).error ==
          nvme::CmbError::InvalidCapabilities);
}

void test_cmb_permission_isolation() {
    nvme::CmbAllocator write_only(
        make_cmb_config(bit(4U), 0U, 8U));
    const auto write_result =
        write_only.allocate(nvme::CMB_WRITE_DATA, nvme::kPageSize);
    CHECK(write_result.ok());
    const auto read_result =
        write_only.allocate(nvme::CMB_READ_DATA, nvme::kPageSize);
    CHECK(read_result.error == nvme::CmbError::PermissionDenied);
    CHECK(read_result.host_fallback);
    CHECK(write_only.allocate(nvme::CMB_SQ, nvme::kPageSize).error ==
          nvme::CmbError::PermissionDenied);
    CHECK(write_only.allocate(nvme::CMB_CQ, nvme::kPageSize).error ==
          nvme::CmbError::PermissionDenied);
    CHECK(write_only.allocate(nvme::CMB_LIST, nvme::kPageSize).error ==
          nvme::CmbError::PermissionDenied);

    const nvme::CmbUsage usages[] = {
        nvme::CMB_SQ, nvme::CMB_CQ, nvme::CMB_LIST, nvme::CMB_READ_DATA,
        nvme::CMB_WRITE_DATA};
    const std::uint32_t permissions[] = {bit(0U), bit(1U), bit(2U), bit(3U),
                                         bit(4U)};
    for (std::size_t index = 0U; index < 5U; ++index) {
        nvme::CmbAllocator isolated(
            make_cmb_config(permissions[index], 0U, 8U));
        for (std::size_t probe = 0U; probe < 5U; ++probe) {
            const auto result =
                isolated.allocate(usages[probe], nvme::kPageSize);
            if (probe == index) {
                CHECK(result.ok());
                CHECK(isolated.release(result.allocation.lease) ==
                      nvme::CmbError::None);
            } else {
                CHECK(result.error == nvme::CmbError::PermissionDenied);
            }
        }
    }
}

void test_cmb_alignment_and_geometry() {
    const std::uint32_t offset_4k = 0x10U;
    nvme::CmbAllocator allocator(make_cmb_config(
        all_cmb_permissions(), 0U, 16U, offset_4k, 0U, 0x200000000ULL));
    const auto first = allocator.allocate(nvme::CMB_SQ, 100U, 64U);
    CHECK(first.ok());
    CHECK(first.allocation.alignment == nvme::kPageSize);
    CHECK(first.allocation.offset % nvme::kPageSize == 0U);
    CHECK(first.allocation.offset == 0U);
    CHECK(first.allocation.bar_offset ==
          static_cast<std::uint64_t>(offset_4k) * nvme::kPageSize);
    CHECK(first.allocation.host_address == 0x200000000ULL);

    const auto second =
        allocator.allocate(nvme::CMB_CQ, nvme::kPageSize, 8192U);
    CHECK(second.ok());
    CHECK(second.allocation.offset % 8192U == 0U);
    CHECK(second.allocation.offset == 8192U);
    CHECK(second.allocation.bar_offset ==
          static_cast<std::uint64_t>(offset_4k) * nvme::kPageSize +
              second.allocation.offset);
    CHECK(allocator.geometry().bar_offset ==
          static_cast<std::uint64_t>(offset_4k) * nvme::kPageSize);
    CHECK(allocator.geometry().bar_end ==
          allocator.geometry().bar_offset + 16U * nvme::kPageSize);

    CHECK(allocator.allocate(nvme::CMB_SQ, 1U, 0U).error ==
          nvme::CmbError::InvalidAlignment);
    CHECK(allocator.allocate(nvme::CMB_SQ, 1U, 3U).error ==
          nvme::CmbError::InvalidAlignment);
    CHECK(allocator.allocate(nvme::CMB_SQ, 0U).error ==
          nvme::CmbError::InvalidSize);
}

void test_cmb_overflow_rejection() {
    nvme::CmbAllocator allocator(make_cmb_config(
        all_cmb_permissions(), 0U, 4U, 0U, 0U, 0x500000000ULL));
    const auto huge =
        allocator.allocate(nvme::CMB_WRITE_DATA,
                           std::numeric_limits<std::uint64_t>::max());
    CHECK(huge.error == nvme::CmbError::Overflow);
    CHECK(allocator.free_bytes() == 4U * nvme::kPageSize);

    nvme::CmbAllocator host_overflow(make_cmb_config(
        all_cmb_permissions(), 0U, 4U, 0U, 0U, 0xFFFFFFFFFFFFF000ULL));
    const auto first =
        host_overflow.allocate(nvme::CMB_WRITE_DATA, nvme::kPageSize);
    CHECK(first.ok());
    CHECK(first.allocation.host_address == 0xFFFFFFFFFFFFF000ULL);
    const std::uint64_t free_before = host_overflow.free_bytes();
    const auto second =
        host_overflow.allocate(nvme::CMB_WRITE_DATA, nvme::kPageSize);
    CHECK(second.error == nvme::CmbError::Overflow);
    CHECK(host_overflow.free_bytes() == free_before);
    CHECK(host_overflow.active_lease_count() == 1U);
}

void test_cmb_fragmentation_and_release() {
    nvme::CmbAllocator allocator(make_cmb_config(
        all_cmb_permissions(), 0U, 5U));
    const auto a = allocator.allocate(nvme::CMB_WRITE_DATA, nvme::kPageSize);
    const auto b = allocator.allocate(nvme::CMB_WRITE_DATA, nvme::kPageSize);
    const auto c = allocator.allocate(nvme::CMB_WRITE_DATA, nvme::kPageSize);
    const auto d = allocator.allocate(nvme::CMB_WRITE_DATA, nvme::kPageSize);
    CHECK(a.ok());
    CHECK(b.ok());
    CHECK(c.ok());
    CHECK(d.ok());
    CHECK(a.allocation.offset == 0U);
    CHECK(b.allocation.offset == 4096U);
    CHECK(c.allocation.offset == 8192U);
    CHECK(d.allocation.offset == 12288U);
    CHECK(allocator.free_span_count() == 1U);

    CHECK(allocator.release(a.allocation.lease) == nvme::CmbError::None);
    CHECK(allocator.release(c.allocation.lease) == nvme::CmbError::None);
    CHECK(allocator.free_span_count() == 3U);
    CHECK(allocator.free_bytes() == 12U * 1024U);
    CHECK(allocator.largest_free_span() == 4U * 1024U);

    const auto fragmented =
        allocator.allocate(nvme::CMB_WRITE_DATA, 12U * 1024U);
    CHECK(fragmented.error == nvme::CmbError::OutOfMemory);
    CHECK(allocator.release(a.allocation.lease) ==
          nvme::CmbError::InvalidLease);
    CHECK(allocator.release(nvme::CmbLease{a.allocation.lease.id,
                                           a.allocation.lease.token + 1U}) ==
          nvme::CmbError::InvalidLease);

    CHECK(allocator.release(b.allocation.lease) == nvme::CmbError::None);
    CHECK(allocator.free_span_count() == 2U);
    CHECK(allocator.largest_free_span() == 12U * 1024U);
    const auto merged =
        allocator.allocate(nvme::CMB_WRITE_DATA, 12U * 1024U);
    CHECK(merged.ok());
    CHECK(merged.allocation.offset == 0U);
    CHECK(allocator.release(d.allocation.lease) == nvme::CmbError::None);
    CHECK(allocator.release(merged.allocation.lease) ==
          nvme::CmbError::None);
    CHECK(allocator.free_span_count() == 1U);
    CHECK(allocator.free_bytes() == 5U * nvme::kPageSize);
}

void test_cmb_layout_gates() {
    const std::uint32_t all_flags =
        bit(3U) | bit(4U) | bit(5U) | bit(6U) | bit(7U);
    const nvme::CmbAllocator strict(make_cmb_config(
        all_cmb_permissions(), 0U, 8U, 0U, 0U));
    CHECK(strict.validate_queue_layout(nvme::CMB_SQ, true, false) ==
          nvme::CmbError::MixedMemoryUnsupported);
    CHECK(strict.validate_queue_layout(nvme::CMB_SQ, false, true) ==
          nvme::CmbError::DiscontiguousUnsupported);
    CHECK(strict.validate_queue_layout(nvme::CMB_SQ, false, false) ==
          nvme::CmbError::None);
    CHECK(strict.validate_list_layout(true, true, true) ==
          nvme::CmbError::MixedMemoryUnsupported);
    CHECK(strict.validate_list_layout(false, true, false) ==
          nvme::CmbError::IndependentLocationUnsupported);
    CHECK(strict.validate_list_layout(false, false, true) ==
          nvme::CmbError::MetadataMixedUnsupported);
    CHECK(strict.validate_queue_layout(nvme::CMB_LIST, true, true) ==
          nvme::CmbError::InvalidUsage);

    const nvme::CmbAllocator flexible(make_cmb_config(
        all_cmb_permissions(), 0U, 8U, 0U, all_flags));
    CHECK(flexible.validate_queue_layout(nvme::CMB_CQ, true, true) ==
          nvme::CmbError::None);
    CHECK(flexible.validate_list_layout(true, true, true) ==
          nvme::CmbError::None);

    const nvme::CmbAllocator no_lists(make_cmb_config(
        all_cmb_permissions() & ~bit(2U), 0U, 8U, 0U, all_flags));
    CHECK(no_lists.validate_list_layout(false, false, false) ==
          nvme::CmbError::PermissionDenied);
}

void test_pmr_register_decode() {
    const std::uint32_t cap_raw = bit(3U) | bit(4U) | (5U << 5U) |
                                  (1U << 8U) | (0xAU << 10U) |
                                  (0x5AU << 16U) | bit(24U);
    const nvme::PmrCap cap = nvme::PmrCap::decode(cap_raw);
    CHECK(cap.rds);
    CHECK(cap.wds);
    CHECK(cap.bir == 5);
    CHECK(cap.pmrtu == 1);
    CHECK(cap.pmrwbm == 0xAU);
    CHECK(cap.pmrto == 0x5AU);
    CHECK(cap.cmss);
    CHECK(cap.valid());
    CHECK(!nvme::PmrCap::decode(cap_raw | bit(0U)).valid());
    CHECK(!nvme::PmrCap::decode(cap_raw | bit(14U)).valid());
    CHECK(!nvme::PmrCap::decode(cap_raw | bit(25U)).valid());
    CHECK(!nvme::PmrCap::decode(bit(3U) | (2U << 8U)).valid());
    CHECK(!nvme::PmrCap::decode(bit(3U) | (1U << 5U)).valid());

    CHECK(nvme::PmrCtl::decode(1U).enable);
    CHECK(nvme::PmrCtl::decode(1U).reserved_clear);
    CHECK(!nvme::PmrCtl::decode(2U).reserved_clear);

    const std::uint32_t sts_raw =
        0xABU | bit(8U) | (2U << 9U) | bit(12U);
    const nvme::PmrSts status = nvme::PmrSts::decode(sts_raw);
    CHECK(status.error == 0xAB);
    CHECK(status.not_ready);
    CHECK(status.hsts == 2);
    CHECK(status.controller_base_address_invalid);
    CHECK(status.health() == nvme::PmrHealth::ReadOnly);
    CHECK(status.valid());
    CHECK(nvme::PmrSts::decode(1U << 9U).health() ==
          nvme::PmrHealth::RestoreError);
    CHECK(nvme::PmrSts::decode(3U << 9U).health() ==
          nvme::PmrHealth::Unreliable);
    CHECK(nvme::PmrSts::decode(4U << 9U).health() ==
          nvme::PmrHealth::Unavailable);
    CHECK(!nvme::PmrSts::decode(4U << 9U).valid());
    CHECK(!nvme::PmrSts::decode(bit(13U)).valid());

    const std::uint32_t ebs_raw = 2U | bit(4U) | (3U << 8U);
    const nvme::PmrEbs ebs = nvme::PmrEbs::decode(ebs_raw);
    CHECK(ebs.pmrszu == 2);
    CHECK(ebs.read_bypass_behavior);
    CHECK(ebs.pmrwbz == 3U);
    CHECK(ebs.unit_bytes == (std::uint64_t{1U} << 20U));
    CHECK(ebs.total_bytes == 3U * (std::uint64_t{1U} << 20U));
    CHECK(ebs.valid_encoding());
    CHECK(nvme::PmrEbs::decode((3U << 8U) | 3U).total_bytes ==
          3U * (std::uint64_t{1U} << 30U));
    CHECK(nvme::PmrEbs::decode(5U << 8U).total_bytes == 5U);
    CHECK(!nvme::PmrEbs::decode(4U).valid_encoding());
    CHECK(!nvme::PmrEbs::decode(bit(5U)).valid_encoding());
}

void test_pmr_state_machine() {
    nvme::PmrRegion region(make_pmr_config());
    CHECK(region.state() == nvme::PmrState::Disabled);
    CHECK(region.begin_disable() == nvme::PmrError::WrongState);
    CHECK(region.complete_enable() == nvme::PmrError::WrongState);
    CHECK(region.acquire(nvme::PmrAccess::Read, 16U).error ==
          nvme::PmrError::Disabled);

    CHECK(region.begin_enable() == nvme::PmrError::None);
    CHECK(region.state() == nvme::PmrState::Enabling);
    CHECK(region.control().enable);
    CHECK(region.acquire(nvme::PmrAccess::Read, 16U).error ==
          nvme::PmrError::NotEnabled);
    CHECK(region.complete_enable() == nvme::PmrError::None);
    CHECK(region.state() == nvme::PmrState::Enabled);
    CHECK(region.generation() == 1U);

    const auto read_handle =
        region.acquire(nvme::PmrAccess::Read, nvme::kPageSize);
    const auto write_handle =
        region.acquire(nvme::PmrAccess::Write, nvme::kPageSize);
    CHECK(read_handle.ok());
    CHECK(write_handle.ok());
    CHECK(region.active_read_handles() == 1U);
    CHECK(region.active_write_handles() == 1U);

    CHECK(region.begin_disable() == nvme::PmrError::Busy);
    CHECK(region.state() == nvme::PmrState::Enabled);
    CHECK(region.release(write_handle.lease) == nvme::PmrError::None);
    CHECK(region.begin_disable() == nvme::PmrError::None);
    CHECK(region.state() == nvme::PmrState::Disabling);
    CHECK(!region.control().enable);
    CHECK(region.acquire(nvme::PmrAccess::Read, 16U).error ==
          nvme::PmrError::Busy);
    CHECK(region.complete_disable() == nvme::PmrError::Busy);
    CHECK(region.release(read_handle.lease) == nvme::PmrError::None);
    CHECK(region.complete_disable() == nvme::PmrError::None);
    CHECK(region.state() == nvme::PmrState::Disabled);

    CHECK(region.begin_enable() == nvme::PmrError::None);
    CHECK(region.complete_enable() == nvme::PmrError::None);
    CHECK(region.generation() == 2U);

    nvme::PmrCtl control;
    control.raw = 0U;
    control.enable = false;
    control.reserved_clear = true;
    CHECK(region.set_control(control) == nvme::PmrError::None);
    CHECK(region.state() == nvme::PmrState::Disabling);
    CHECK(region.complete_disable() == nvme::PmrError::None);
    CHECK(region.set_control(nvme::PmrCtl::decode(1U)) ==
          nvme::PmrError::None);
    CHECK(region.state() == nvme::PmrState::Enabling);
    CHECK(region.set_control(nvme::PmrCtl::decode(1U)) ==
          nvme::PmrError::None);
    CHECK(region.set_control(nvme::PmrCtl::decode(2U)) ==
          nvme::PmrError::InvalidRegister);
}

void test_pmr_fault_degradation() {
    nvme::PmrRegion region(make_pmr_config());
    enable_pmr(region);
    const auto read_handle =
        region.acquire(nvme::PmrAccess::Read, nvme::kPageSize);
    const auto write_handle =
        region.acquire(nvme::PmrAccess::Write, nvme::kPageSize);
    CHECK(read_handle.ok());
    CHECK(write_handle.ok());

    CHECK(region.apply_status(nvme::PmrSts::decode(2U << 9U)) ==
          nvme::PmrError::None);
    CHECK(region.health() == nvme::PmrHealth::ReadOnly);
    CHECK(region.acquire(nvme::PmrAccess::Write, nvme::kPageSize).error ==
          nvme::PmrError::HealthReadOnly);
    const auto read_while_ro =
        region.acquire(nvme::PmrAccess::Read, nvme::kPageSize);
    CHECK(read_while_ro.ok());
    CHECK(region.release(read_while_ro.lease) == nvme::PmrError::None);
    CHECK(region.release(write_handle.lease) == nvme::PmrError::None);
    CHECK(region.begin_disable() == nvme::PmrError::None);
    CHECK(region.state() == nvme::PmrState::Disabling);
    CHECK(region.release(read_handle.lease) == nvme::PmrError::None);
    CHECK(region.complete_disable() == nvme::PmrError::None);

    nvme::PmrRegion unreliable(make_pmr_config());
    enable_pmr(unreliable);
    const auto existing =
        unreliable.acquire(nvme::PmrAccess::Read, 512U);
    CHECK(existing.ok());
    CHECK(unreliable.apply_status(nvme::PmrSts::decode(3U << 9U)) ==
          nvme::PmrError::None);
    CHECK(unreliable.health() == nvme::PmrHealth::Unreliable);
    CHECK(unreliable.acquire(nvme::PmrAccess::Write, 512U).error ==
          nvme::PmrError::HealthUnavailable);
    CHECK(unreliable.acquire(nvme::PmrAccess::Read, 512U).error ==
          nvme::PmrError::HealthUnavailable);
    CHECK(unreliable.release(existing.lease) == nvme::PmrError::None);
    CHECK(unreliable.apply_status(nvme::PmrSts::decode(4U << 9U)) ==
          nvme::PmrError::InvalidRegister);
    CHECK(unreliable.health() == nvme::PmrHealth::Unreliable);

    nvme::PmrRegion ready_gate(make_pmr_config());
    enable_pmr(ready_gate);
    CHECK(ready_gate.apply_status(nvme::PmrSts::decode(bit(8U))) ==
          nvme::PmrError::None);
    CHECK(ready_gate.acquire(nvme::PmrAccess::Read, 8U).error ==
          nvme::PmrError::NotReady);
    CHECK(ready_gate.apply_status(nvme::PmrSts::decode(bit(12U))) ==
          nvme::PmrError::None);
    CHECK(ready_gate.health() == nvme::PmrHealth::Unavailable);
    CHECK(ready_gate.acquire(nvme::PmrAccess::Read, 8U).error ==
          nvme::PmrError::ControllerBaseAddressInvalid);
    CHECK(ready_gate.apply_status(nvme::PmrSts::decode(0U)) ==
          nvme::PmrError::None);
    CHECK(ready_gate.acquire(nvme::PmrAccess::Read, 8U).ok());
}

void test_pmr_write_barrier() {
    nvme::PmrRegion region(make_pmr_config());
    enable_pmr(region);
    const auto read_handle =
        region.acquire(nvme::PmrAccess::Read, nvme::kPageSize);
    const auto write_handle =
        region.acquire(nvme::PmrAccess::Write, nvme::kPageSize);
    CHECK(read_handle.ok());
    CHECK(write_handle.ok());

    CHECK(region.begin_write_barrier() == nvme::PmrError::None);
    CHECK(region.poll_write_barrier() ==
          nvme::PmrBarrierStatus::Pending);
    CHECK(region.acquire(nvme::PmrAccess::Write, nvme::kPageSize).error ==
          nvme::PmrError::BarrierPending);
    const auto read_during_barrier =
        region.acquire(nvme::PmrAccess::Read, nvme::kPageSize);
    CHECK(read_during_barrier.ok());
    CHECK(region.end_write_barrier() == nvme::PmrError::BarrierPending);
    CHECK(region.barrier(1U) == nvme::PmrBarrierStatus::Pending);

    CHECK(region.release(write_handle.lease) == nvme::PmrError::None);
    CHECK(region.poll_write_barrier() ==
          nvme::PmrBarrierStatus::Complete);
    CHECK(region.barrier(1U) == nvme::PmrBarrierStatus::Complete);
    CHECK(region.end_write_barrier() == nvme::PmrError::None);
    const auto after_barrier =
        region.acquire(nvme::PmrAccess::Write, nvme::kPageSize);
    CHECK(after_barrier.ok());
    CHECK(region.barrier(0U) == nvme::PmrBarrierStatus::Invalid);
    CHECK(region.barrier(2U) == nvme::PmrBarrierStatus::Invalid);
    CHECK(region.release(after_barrier.lease) == nvme::PmrError::None);
    CHECK(region.release(read_during_barrier.lease) == nvme::PmrError::None);
    CHECK(region.release(read_handle.lease) == nvme::PmrError::None);
    CHECK(region.begin_disable() == nvme::PmrError::None);
    CHECK(region.complete_disable() == nvme::PmrError::None);
    CHECK(region.begin_write_barrier() == nvme::PmrError::Disabled);
    CHECK(region.barrier(1U) == nvme::PmrBarrierStatus::Complete);

    CHECK(region.begin_enable() == nvme::PmrError::None);
    CHECK(region.complete_enable() == nvme::PmrError::None);
    CHECK(region.generation() == 2U);
    CHECK(region.barrier(1U) == nvme::PmrBarrierStatus::Complete);
    CHECK(region.begin_write_barrier() == nvme::PmrError::None);
    const auto generation_two_write =
        region.acquire(nvme::PmrAccess::Write, 64U);
    CHECK(generation_two_write.error == nvme::PmrError::BarrierPending);
    CHECK(region.end_write_barrier() == nvme::PmrError::None);
}

void test_pmr_allocation_and_capabilities() {
    nvme::PmrRegion region(make_pmr_config());
    enable_pmr(region);
    const auto first =
        region.acquire(nvme::PmrAccess::Read, 4096U, 4096U);
    const auto second =
        region.acquire(nvme::PmrAccess::Read, 4096U, 4096U);
    CHECK(first.ok());
    CHECK(second.ok());
    CHECK(first.lease.offset == 0U);
    CHECK(second.lease.offset == 4096U);
    CHECK(region.release(first.lease) == nvme::PmrError::None);
    CHECK(region.release(second.lease) == nvme::PmrError::None);
    CHECK(region.free_span_count() == 1U);
    CHECK(region.free_bytes() == 16U * 1024U);

    const auto large = region.acquire(nvme::PmrAccess::Read, 12U * 1024U);
    CHECK(large.ok());
    CHECK(region.acquire(nvme::PmrAccess::Read, 5U * 1024U).error ==
          nvme::PmrError::OutOfMemory);
    CHECK(region.acquire(nvme::PmrAccess::Read,
                         std::numeric_limits<std::uint64_t>::max())
              .error == nvme::PmrError::Overflow);
    CHECK(region.acquire(nvme::PmrAccess::Read, 8U, 3U).error ==
          nvme::PmrError::InvalidAlignment);
    CHECK(region.acquire(nvme::PmrAccess::Read, 0U).error ==
          nvme::PmrError::InvalidSize);
    CHECK(region.release(nvme::PmrLease{large.lease.id,
                                        large.lease.token + 1U,
                                        large.lease.access,
                                        large.lease.generation,
                                        large.lease.offset,
                                        large.lease.size,
                                        large.lease.alignment}) ==
          nvme::PmrError::InvalidLease);
    CHECK(region.release(large.lease) == nvme::PmrError::None);

    nvme::PmrRegion read_only_cap(make_pmr_config(true, false));
    enable_pmr(read_only_cap);
    CHECK(read_only_cap.acquire(nvme::PmrAccess::Read, 8U).ok());
    CHECK(read_only_cap.acquire(nvme::PmrAccess::Write, 8U).error ==
          nvme::PmrError::WriteUnsupported);

    nvme::PmrRegion write_only_cap(make_pmr_config(false, true));
    enable_pmr(write_only_cap);
    CHECK(write_only_cap.acquire(nvme::PmrAccess::Write, 8U).ok());
    CHECK(write_only_cap.acquire(nvme::PmrAccess::Read, 8U).error ==
          nvme::PmrError::ReadUnsupported);

    nvme::PmrRegion no_caps(make_pmr_config(false, false));
    CHECK(no_caps.configuration_error() ==
          nvme::PmrError::InvalidCapabilities);
    CHECK(no_caps.begin_enable() == nvme::PmrError::InvalidCapabilities);

    nvme::PmrConfig ebs_sized = make_pmr_config(true, true, 0U, 0U, 2U, 2U);
    nvme::PmrRegion ebs_region(ebs_sized);
    CHECK(ebs_region.capacity() == 2U * (std::uint64_t{1U} << 20U));
}

void test_pmr_apply_capabilities() {
    nvme::PmrRegion region(make_pmr_config());
    CHECK(region.apply_capabilities(
              nvme::PmrCap::decode(bit(3U) | bit(4U) | bit(0U))) ==
          nvme::PmrError::InvalidRegister);
    CHECK(region.apply_capabilities(nvme::PmrCap::decode(bit(3U))) ==
          nvme::PmrError::None);
    enable_pmr(region);
    CHECK(region.acquire(nvme::PmrAccess::Write, 8U).error ==
          nvme::PmrError::WriteUnsupported);
    CHECK(region.acquire(nvme::PmrAccess::Read, 8U).ok());
}

using TestFunction = void (*)();

struct TestCase {
    const char* name;
    TestFunction function;
};

}  // namespace

int main() {
    const TestCase tests[] = {
        {"CMBLOC decode", test_cmbloc_decode},
        {"CMBSZ decode", test_cmbsz_decode},
        {"MemorySpaceControl decode", test_memory_space_control},
        {"CMB dual enable gate", test_cmb_dual_enable_gate},
        {"CMB permission isolation", test_cmb_permission_isolation},
        {"CMB alignment and geometry", test_cmb_alignment_and_geometry},
        {"CMB overflow rejection", test_cmb_overflow_rejection},
        {"CMB fragmentation and release", test_cmb_fragmentation_and_release},
        {"CMB layout gates", test_cmb_layout_gates},
        {"PMR register decode", test_pmr_register_decode},
        {"PMR state machine", test_pmr_state_machine},
        {"PMR fault degradation", test_pmr_fault_degradation},
        {"PMR write barrier", test_pmr_write_barrier},
        {"PMR allocation and capabilities", test_pmr_allocation_and_capabilities},
        {"PMR apply capabilities", test_pmr_apply_capabilities},
    };

    for (const TestCase& test : tests) {
        const int before = failures;
        test.function();
        std::cout << (failures == before ? "[PASS] " : "[FAIL] ") << test.name
                  << '\n';
    }

    std::cout << checks << " checks, " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
