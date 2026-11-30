#include <ept/ept.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK_TRUE(condition)                                                \
  do {                                                                       \
    if (!(condition)) {                                                      \
      std::cerr << "FAIL " << __LINE__ << ": " #condition << "\n";           \
      ++g_failures;                                                          \
    }                                                                        \
  } while (0)

#define CHECK_U64(actual, expected)                                          \
  do {                                                                       \
    const ept::u64 actual_value = static_cast<ept::u64>(actual);             \
    const ept::u64 expected_value = static_cast<ept::u64>(expected);         \
    if (actual_value != expected_value) {                                    \
      std::cerr << "FAIL " << __LINE__ << ": " #actual " == " #expected      \
                << " (0x" << std::hex << actual_value << " != 0x"            \
                << expected_value << std::dec << ")\n";                      \
      ++g_failures;                                                          \
    }                                                                        \
  } while (0)

using ept::Access;
using ept::CpuMode;
using ept::DirtyMode;
using ept::EptConfig;
using ept::EptMisconfigReason;
using ept::EptPageTable;
using ept::EptStatus;
using ept::EptViolationReason;
using ept::InvalidationPlan;
using ept::InveptScope;
using ept::MemoryType;
using ept::Permissions;
using ept::u64;

void test_bit_layout() {
  static_assert(ept::bit::Read == 0x1ull, "R bit");
  static_assert(ept::bit::Write == 0x2ull, "W bit");
  static_assert(ept::bit::Execute == 0x4ull, "X bit");
  static_assert(ept::bit::IgnorePat == 0x40ull, "IPAT bit");
  static_assert(ept::bit::PageSize == 0x80ull, "PS bit");
  static_assert(ept::bit::Accessed == 0x100ull, "A bit");
  static_assert(ept::bit::Dirty == 0x200ull, "D bit");
  static_assert(ept::bit::ExecuteUser == 0x400ull, "XU bit");
  static_assert(ept::bit::PhysMask4K == 0x000FFFFFFFFFF000ull, "4K PA mask");
  static_assert(ept::bit::PhysMask2M == 0x000FFFFFFFE00000ull, "2M PA mask");
  static_assert(ept::bit::PhysMask1G == 0x000FFFFFC0000000ull, "1G PA mask");
  static_assert(ept::kPage4K == 4096ull, "4K size");
  static_assert(ept::kPage2M == 2097152ull, "2M size");
  static_assert(ept::kPage1G == 1073741824ull, "1G size");

  CHECK_TRUE(ept::page_size_for_level(1) == ept::kPage4K);
  CHECK_TRUE(ept::page_size_for_level(2) == ept::kPage2M);
  CHECK_TRUE(ept::page_size_for_level(3) == ept::kPage1G);
  CHECK_TRUE(ept::level_for_page_size(ept::kPage4K) == 1);
  CHECK_TRUE(ept::level_for_page_size(ept::kPage2M) == 2);
  CHECK_TRUE(ept::level_for_page_size(ept::kPage1G) == 3);

  CHECK_TRUE(ept::is_valid_emt(0));
  CHECK_TRUE(ept::is_valid_emt(1));
  CHECK_TRUE(!ept::is_valid_emt(2));
  CHECK_TRUE(!ept::is_valid_emt(3));
  CHECK_TRUE(ept::is_valid_emt(4));
  CHECK_TRUE(ept::is_valid_emt(5));
  CHECK_TRUE(ept::is_valid_emt(6));
  CHECK_TRUE(!ept::is_valid_emt(7));

  const u64 entry = ept::bit::Read | ept::bit::Write | ept::bit::Execute |
                    ept::bit::IgnorePat | ept::bit::PageSize |
                    ept::bit::Accessed | ept::bit::Dirty |
                    ept::bit::ExecuteUser |
                    (static_cast<u64>(MemoryType::WB) << ept::bit::EmtShift) |
                    (0x12345000ull & ept::bit::PhysMask4K);
  CHECK_TRUE((entry & ept::bit::Read) != 0);
  CHECK_TRUE((entry & ept::bit::Write) != 0);
  CHECK_TRUE((entry & ept::bit::Execute) != 0);
  CHECK_TRUE((entry & ept::bit::IgnorePat) != 0);
  CHECK_TRUE(ept::entry_has_ps(entry));
  CHECK_TRUE(ept::entry_emt(entry) == static_cast<unsigned>(MemoryType::WB));

  const Permissions rw = Permissions::rw();
  const Permissions ro = Permissions::ro();
  CHECK_TRUE(ept::covers(rw, ro));
  CHECK_TRUE(!ept::covers(ro, rw));
  CHECK_TRUE(ept::covers(Permissions::rwx(), Permissions::rx()));
  CHECK_TRUE(!ept::covers(Permissions::rx_supervisor(), Permissions::rx()));
}

void test_basic_map_translate() {
  EptConfig cfg;
  cfg.eptp = 0x1000;
  EptPageTable ept(cfg);

  const ept::MapResult map = ept.map_range(0x2000, 0x8000, ept::kPage4K,
                                           Permissions::rw(),
                                           MemoryType::WB);
  CHECK_TRUE(map.ok());
  CHECK_U64(map.mappings.size(), 1);
  CHECK_U64(map.mappings[0].level, 1);
  CHECK_U64(map.mappings[0].size, ept::kPage4K);
  CHECK_TRUE(!map.plan.required());

  const ept::WalkResult read = ept.query(0x2123, Access::Read);
  CHECK_TRUE(read.ok());
  CHECK_U64(read.hpa, 0x8123);
  CHECK_U64(read.level, 1);
  CHECK_U64(read.page_size, ept::kPage4K);
  CHECK_TRUE(read.effective.read);
  CHECK_TRUE(read.effective.write);
  CHECK_TRUE(!read.effective.execute);

  const ept::WalkResult write = ept.query(0x2123, Access::Write);
  CHECK_TRUE(write.ok());
  CHECK_U64(write.hpa, 0x8123);

  const ept::MapResult ro_map = ept.map_range(0x4000, 0xA000, ept::kPage4K,
                                              Permissions::ro(),
                                              MemoryType::WB);
  CHECK_TRUE(ro_map.ok());
  const ept::WalkResult ro_write = ept.query(0x4000, Access::Write);
  CHECK_TRUE(ro_write.violation_is(EptViolationReason::WriteDenied));
  CHECK_TRUE((ro_write.denied & static_cast<ept::u8>(Access::Write)) != 0);
  CHECK_TRUE(ept.query(0x4000, Access::Read).ok());

  const ept::MapResult rx_map = ept.map_range(0x6000, 0xC000, ept::kPage4K,
                                              Permissions::rx(),
                                              MemoryType::WT);
  CHECK_TRUE(rx_map.ok());
  CHECK_TRUE(ept.query(0x6000, Access::Execute).ok());
  CHECK_TRUE(ept.query(0x6000, Access::Read).ok());
  CHECK_TRUE(ept.query(0x6000, Access::Write)
                 .violation_is(EptViolationReason::WriteDenied));

  const ept::WalkResult absent = ept.query(0x9000, Access::Read);
  CHECK_TRUE(absent.violation_is(EptViolationReason::NotPresent));

  EptConfig limited;
  limited.max_gpa_bits = 48;
  EptPageTable limited_ept(limited);
  CHECK_TRUE(limited_ept.query(1ull << 48, Access::Read)
                 .violation_is(EptViolationReason::GpaOutOfRange));

  const ept::MapResult bad_perm = ept.map_range(
      0x10000, 0x10000, ept::kPage4K, Permissions{false, true, false, true},
      MemoryType::WB);
  CHECK_TRUE(bad_perm.status == ept::MapStatus::InvalidArgument);
  const ept::MapResult misaligned = ept.map_range(
      0x10001, 0x10000, ept::kPage4K, Permissions::rw(), MemoryType::WB);
  CHECK_TRUE(misaligned.status == ept::MapStatus::Misaligned);
  const ept::MapResult zero = ept.map_range(
      0x10000, 0x10000, 0, Permissions::rw(), MemoryType::WB);
  CHECK_TRUE(zero.status == ept::MapStatus::InvalidArgument);
}

void test_granularity() {
  EptPageTable ept(EptConfig{});

  const ept::MapResult one_g = ept.map_range(
      ept::kPage1G, 2ull * ept::kPage1G, ept::kPage1G, Permissions::rw(),
      MemoryType::WB);
  CHECK_TRUE(one_g.ok());
  CHECK_U64(one_g.mappings.size(), 1);
  CHECK_U64(one_g.mappings[0].level, 3);
  CHECK_U64(one_g.mappings[0].size, ept::kPage1G);
  CHECK_TRUE(ept.query(ept::kPage1G + 0x1234, Access::Read).ok());
  CHECK_U64(ept.query(ept::kPage1G + 0x1234, Access::Read).level, 3);

  const u64 base2m = 4ull * ept::kPage1G;
  const ept::MapResult two_m = ept.map_range(
      base2m, base2m, ept::kPage2M, Permissions::rw(), MemoryType::WB);
  CHECK_TRUE(two_m.ok());
  CHECK_U64(two_m.mappings.size(), 1);
  CHECK_U64(two_m.mappings[0].level, 2);

  const u64 base4k = 6ull * ept::kPage1G;
  const ept::MapResult four_k = ept.map_range(
      base4k, base4k, ept::kPage4K, Permissions::rw(), MemoryType::WB);
  CHECK_TRUE(four_k.ok());
  CHECK_U64(four_k.mappings.size(), 1);
  CHECK_U64(four_k.mappings[0].level, 1);

  const u64 mixed = 8ull * ept::kPage1G;
  const u64 mixed_size = ept::kPage1G + ept::kPage2M + ept::kPage4K;
  const ept::MapResult mixed_map =
      ept.map_range(mixed, mixed, mixed_size, Permissions::rw(),
                    MemoryType::WB);
  CHECK_TRUE(mixed_map.ok());
  CHECK_U64(mixed_map.mappings.size(), 3);
  CHECK_U64(mixed_map.mappings[0].level, 3);
  CHECK_U64(mixed_map.mappings[1].level, 2);
  CHECK_U64(mixed_map.mappings[2].level, 1);
  CHECK_U64(mixed_map.mappings[0].size + mixed_map.mappings[1].size +
                mixed_map.mappings[2].size,
            mixed_size);

  EptConfig no_1g;
  no_1g.one_gb_pages_supported = false;
  EptPageTable no_1g_ept(no_1g);
  const ept::MapResult split_map = no_1g_ept.map_range(
      0, 0, ept::kPage1G, Permissions::rw(), MemoryType::WB);
  CHECK_TRUE(split_map.ok());
  CHECK_U64(split_map.mappings.size(), 512);
  for (const ept::Mapping& mapping : split_map.mappings) {
    CHECK_U64(mapping.level, 2);
    CHECK_U64(mapping.size, ept::kPage2M);
  }
}

void test_split_inheritance() {
  EptConfig cfg;
  cfg.eptp = 0x2000;
  cfg.ad_enabled = true;
  EptPageTable ept(cfg);

  const u64 base = 0;
  const u64 hpa = 0x40000000ull;
  const ept::MapResult map = ept.map_range(
      base, hpa, ept::kPage1G, Permissions::rwx(), MemoryType::WB);
  CHECK_TRUE(map.ok());
  CHECK_U64(map.mappings.size(), 1);
  CHECK_U64(map.mappings[0].level, 3);

  const ept::WalkResult touched =
      ept.walk(0x1234, Access::Read | Access::Write);
  CHECK_TRUE(touched.ok());
  CHECK_TRUE(touched.accessed);
  CHECK_TRUE(touched.dirty);
  const u64* p1g = ept.entry_ptr(3, 0);
  CHECK_TRUE(p1g != nullptr);
  CHECK_TRUE((*p1g & ept::bit::Accessed) != 0);
  CHECK_TRUE((*p1g & ept::bit::Dirty) != 0);
  CHECK_TRUE((*p1g & ept::bit::PageSize) != 0);

  const ept::SplitResult to_2m = ept.split_huge_page(0x1234, 2);
  CHECK_TRUE(to_2m.ok());
  CHECK_TRUE(to_2m.changed);
  CHECK_U64(to_2m.from_level, 3);
  CHECK_U64(to_2m.to_level, 2);
  CHECK_TRUE(to_2m.plan.scope == InveptScope::SingleContext);
  CHECK_U64(to_2m.plan.ranges.size(), 1);
  CHECK_U64(to_2m.plan.ranges[0].gpa, 0);
  CHECK_U64(to_2m.plan.ranges[0].size, ept::kPage1G);

  for (u64 i = 0; i < 512; ++i) {
    const u64 gpa = i * ept::kPage2M;
    const u64* entry = ept.entry_ptr(2, gpa);
    CHECK_TRUE(entry != nullptr);
    if (entry == nullptr) {
      continue;
    }
    CHECK_TRUE((*entry & ept::bit::Read) != 0);
    CHECK_TRUE((*entry & ept::bit::Write) != 0);
    CHECK_TRUE((*entry & ept::bit::Execute) != 0);
    CHECK_TRUE((*entry & ept::bit::ExecuteUser) != 0);
    CHECK_TRUE((*entry & ept::bit::PageSize) != 0);
    CHECK_TRUE((*entry & ept::bit::IgnorePat) != 0);
    CHECK_TRUE((*entry & ept::bit::Accessed) != 0);
    CHECK_TRUE((*entry & ept::bit::Dirty) != 0);
    CHECK_U64(ept::entry_emt(*entry), static_cast<unsigned>(MemoryType::WB));
    CHECK_TRUE((*entry & ept::bit::ReservedLow2M) == 0);
    CHECK_U64(*entry & ept::bit::PhysMask2M, hpa + i * ept::kPage2M);
    CHECK_U64(ept.query(gpa + 0x10, Access::Read).level, 2);
  }

  const ept::SplitResult to_4k = ept.split_huge_page(0x1234, 1);
  CHECK_TRUE(to_4k.ok());
  CHECK_TRUE(to_4k.changed);
  CHECK_U64(to_4k.from_level, 2);
  CHECK_U64(to_4k.to_level, 1);
  CHECK_TRUE(to_4k.plan.scope == InveptScope::SingleContext);

  for (u64 i = 0; i < 512; ++i) {
    const u64 gpa = i * ept::kPage4K;
    const u64* entry = ept.entry_ptr(1, gpa);
    CHECK_TRUE(entry != nullptr);
    if (entry == nullptr) {
      continue;
    }
    CHECK_TRUE((*entry & ept::bit::Read) != 0);
    CHECK_TRUE((*entry & ept::bit::Write) != 0);
    CHECK_TRUE((*entry & ept::bit::Execute) != 0);
    CHECK_TRUE((*entry & ept::bit::ExecuteUser) != 0);
    CHECK_TRUE((*entry & ept::bit::PageSize) == 0);
    CHECK_TRUE((*entry & ept::bit::IgnorePat) != 0);
    CHECK_TRUE((*entry & ept::bit::Accessed) != 0);
    CHECK_TRUE((*entry & ept::bit::Dirty) != 0);
    CHECK_U64(ept::entry_emt(*entry), static_cast<unsigned>(MemoryType::WB));
    CHECK_U64(*entry & ept::bit::PhysMask4K, hpa + i * ept::kPage4K);
    CHECK_U64(ept.query(gpa + 0x10, Access::Read).level, 1);
  }

  const u64* neighbor = ept.entry_ptr(2, ept::kPage2M);
  CHECK_TRUE(neighbor != nullptr);
  CHECK_TRUE((*neighbor & ept::bit::PageSize) != 0);
  CHECK_TRUE((*neighbor & ept::bit::Accessed) != 0);
  CHECK_TRUE((*neighbor & ept::bit::Dirty) != 0);

  const ept::SplitResult again = ept.split_huge_page(0x1234, 1);
  CHECK_TRUE(again.status == ept::SplitStatus::AlreadySmall);
  CHECK_TRUE(!again.changed);
  CHECK_TRUE(!again.plan.required());
}

void test_misconfig() {
  EptConfig cfg;
  cfg.eptp = 0x3000;

  {
    EptPageTable ept(cfg);
    CHECK_TRUE(ept.map_range(0, 0, ept::kPage4K, Permissions::rw(),
                             MemoryType::WB)
                   .ok());
    u64* leaf = ept.entry_ptr(1, 0);
    CHECK_TRUE(leaf != nullptr);
    *leaf = (*leaf & ~ept::bit::Read) | ept::bit::Write;
    const ept::WalkResult result = ept.query(0, Access::Read);
    CHECK_TRUE(result.misconfig_is(EptMisconfigReason::WriteOnlyEntry));
    CHECK_U64(result.misconfig_level, 1);
  }

  for (const unsigned bad_emt : {2u, 3u, 7u}) {
    EptPageTable ept(cfg);
    CHECK_TRUE(ept.map_range(0, 0, ept::kPage4K, Permissions::rw(),
                             MemoryType::WB)
                   .ok());
    u64* leaf = ept.entry_ptr(1, 0);
    CHECK_TRUE(leaf != nullptr);
    *leaf = (*leaf & ~ept::bit::EmtMask) |
            (static_cast<u64>(bad_emt) << ept::bit::EmtShift);
    const ept::WalkResult result = ept.query(0, Access::Read);
    CHECK_TRUE(result.misconfig_is(EptMisconfigReason::InvalidMemoryType));
  }

  {
    EptPageTable ept(cfg);
    CHECK_TRUE(ept.map_range(0, 0, ept::kPage2M, Permissions::rw(),
                             MemoryType::WB)
                   .ok());
    u64* pde = ept.entry_ptr(2, 0);
    CHECK_TRUE(pde != nullptr);
    *pde = (*pde & ~ept::bit::EmtMask) |
           (2ull << ept::bit::EmtShift);
    CHECK_TRUE(ept.query(0, Access::Read)
                   .misconfig_is(EptMisconfigReason::InvalidMemoryType));
  }

  {
    EptPageTable ept(cfg);
    CHECK_TRUE(ept.map_range(0, 0, ept::kPage1G, Permissions::rw(),
                             MemoryType::WB)
                   .ok());
    u64* pdpte = ept.entry_ptr(3, 0);
    CHECK_TRUE(pdpte != nullptr);
    *pdpte = (*pdpte & ~ept::bit::EmtMask) |
             (7ull << ept::bit::EmtShift);
    CHECK_TRUE(ept.query(0, Access::Read)
                   .misconfig_is(EptMisconfigReason::InvalidMemoryType));
  }

  {
    EptConfig limited = cfg;
    limited.max_phy_addr_bits = 48;
    EptPageTable ept(limited);
    CHECK_TRUE(ept.map_range(0, 0, ept::kPage4K, Permissions::rw(),
                             MemoryType::WB)
                   .ok());
    u64* leaf = ept.entry_ptr(1, 0);
    CHECK_TRUE(leaf != nullptr);
    *leaf |= (1ull << 50);
    const ept::WalkResult result = ept.query(0, Access::Read);
    CHECK_TRUE(result.misconfig_is(
        EptMisconfigReason::PhysicalAddressOutOfRange));
  }

  {
    EptPageTable ept(cfg);
    CHECK_TRUE(ept.map_range(0, 0, ept::kPage2M, Permissions::rw(),
                             MemoryType::WB)
                   .ok());
    u64* pde = ept.entry_ptr(2, 0);
    CHECK_TRUE(pde != nullptr);
    *pde |= (1ull << 12);
    const ept::WalkResult result = ept.query(0, Access::Read);
    CHECK_TRUE(result.misconfig_is(EptMisconfigReason::ReservedBitHugePage));
  }

  {
    EptPageTable ept(cfg);
    CHECK_TRUE(ept.map_range(0, 0, ept::kPage1G, Permissions::rw(),
                             MemoryType::WB)
                   .ok());
    u64* pdpte = ept.entry_ptr(3, 0);
    CHECK_TRUE(pdpte != nullptr);
    *pdpte |= (1ull << 12);
    const ept::WalkResult result = ept.query(0, Access::Read);
    CHECK_TRUE(result.misconfig_is(EptMisconfigReason::ReservedBitHugePage));
  }

  {
    EptPageTable ept(cfg);
    CHECK_TRUE(ept.map_range(0, 0, ept::kPage4K, Permissions::rw(),
                             MemoryType::WB)
                   .ok());
    u64* pml4e = ept.entry_ptr(4, 0);
    CHECK_TRUE(pml4e != nullptr);
    *pml4e |= ept::bit::PageSize;
    const ept::WalkResult result = ept.query(0, Access::Read);
    CHECK_TRUE(result.misconfig_is(EptMisconfigReason::PsInPml4e));
  }

  {
    EptConfig no_1g = cfg;
    no_1g.one_gb_pages_supported = false;
    EptPageTable ept(no_1g);
    CHECK_TRUE(ept.map_range(0, 0, ept::kPage4K, Permissions::rw(),
                             MemoryType::WB)
                   .ok());
    u64* pdpte = ept.entry_ptr(3, 0);
    CHECK_TRUE(pdpte != nullptr);
    *pdpte |= ept::bit::PageSize;
    const ept::WalkResult result = ept.query(0, Access::Read);
    CHECK_TRUE(
        result.misconfig_is(EptMisconfigReason::UnsupportedOneGigPage));
  }

  {
    EptPageTable ept(cfg);
    CHECK_TRUE(ept.map_range(0, 0, ept::kPage4K, Permissions::rw(),
                             MemoryType::WB)
                   .ok());
    u64* pml4e = ept.entry_ptr(4, 0);
    CHECK_TRUE(pml4e != nullptr);
    *pml4e = (*pml4e & ~ept::bit::PhysMask4K) | (0xFFFFull << 12);
    const ept::WalkResult result = ept.query(0, Access::Read);
    CHECK_TRUE(result.misconfig_is(EptMisconfigReason::InvalidTablePointer));
  }

  {
    EptConfig strict = cfg;
    strict.strict_high_ignored_bits = true;
    EptPageTable ept(strict);
    CHECK_TRUE(ept.map_range(0, 0, ept::kPage4K, Permissions::rw(),
                             MemoryType::WB)
                   .ok());
    u64* leaf = ept.entry_ptr(1, 0);
    CHECK_TRUE(leaf != nullptr);
    *leaf |= (1ull << 52);
    const ept::WalkResult result = ept.query(0, Access::Read);
    CHECK_TRUE(result.misconfig_is(EptMisconfigReason::ReservedHighBits));
  }

  {
    EptConfig limited = cfg;
    limited.max_phy_addr_bits = 48;
    EptPageTable ept(limited);
    CHECK_TRUE(ept.map_range(0, 0, ept::kPage4K, Permissions::rw(),
                             MemoryType::WB)
                   .ok());
    u64* pml4e = ept.entry_ptr(4, 0);
    CHECK_TRUE(pml4e != nullptr);
    *pml4e |= (1ull << 50);
    CHECK_TRUE(ept.query(0, Access::Read)
                   .misconfig_is(
                       EptMisconfigReason::PhysicalAddressOutOfRange));
  }

  {
    EptConfig strict = cfg;
    strict.strict_high_ignored_bits = true;
    EptPageTable ept(strict);
    CHECK_TRUE(ept.map_range(0, 0, ept::kPage4K, Permissions::rw(),
                             MemoryType::WB)
                   .ok());
    u64* pml4e = ept.entry_ptr(4, 0);
    CHECK_TRUE(pml4e != nullptr);
    *pml4e |= (1ull << 52);
    CHECK_TRUE(ept.query(0, Access::Read)
                   .misconfig_is(EptMisconfigReason::ReservedHighBits));
  }

  {
    EptPageTable ept(cfg);
    CHECK_TRUE(ept.map_range(0, 0, ept::kPage4K, Permissions::rwx(),
                             MemoryType::WB)
                   .ok());
    u64* leaf = ept.entry_ptr(1, 0);
    CHECK_TRUE(leaf != nullptr);
    *leaf |= ept::bit::PageSize;
    const ept::WalkResult result = ept.query(0, Access::Read);
    CHECK_TRUE(result.ok());
    CHECK_U64(result.level, 1);
  }

  {
    EptPageTable ept(cfg);
    CHECK_TRUE(ept.map_range(0, 0, ept::kPage4K, Permissions::rw(),
                             MemoryType::WB)
                   .ok());
    u64* leaf = ept.entry_ptr(1, 0);
    CHECK_TRUE(leaf != nullptr);
    *leaf |= ept::bit::SuppressVe;
    CHECK_TRUE(ept.query(0, Access::Read).ok());
  }

  {
    EptPageTable ept(cfg);
    CHECK_TRUE(ept.map_range(0, 0, ept::kPage4K, Permissions::rwx(),
                             MemoryType::WB)
                   .ok());
    u64* pdpte = ept.entry_ptr(3, 0);
    CHECK_TRUE(pdpte != nullptr);
    *pdpte &= ~(ept::bit::Write | ept::bit::Execute);
    CHECK_TRUE(ept.query(0, Access::Read).ok());
    CHECK_TRUE(ept.query(0, Access::Write)
                   .violation_is(EptViolationReason::WriteDenied));
    CHECK_TRUE(ept.query(0, Access::Execute)
                   .violation_is(EptViolationReason::ExecuteDenied));
  }

  {
    EptPageTable ept(cfg);
    CHECK_TRUE(ept.map_range(0, 0, ept::kPage4K, Permissions::rwx(),
                             MemoryType::WB)
                   .ok());
    u64* pdpte = ept.entry_ptr(3, 0);
    CHECK_TRUE(pdpte != nullptr);
    *pdpte = (*pdpte | ept::bit::Write) & ~ept::bit::Read;
    const ept::WalkResult result = ept.query(0, Access::Read);
    CHECK_TRUE(result.misconfig_is(EptMisconfigReason::WriteOnlyEntry));
    CHECK_U64(result.misconfig_level, 3);
  }
}

void test_overwrite_and_subrange_split() {
  EptPageTable ept(EptConfig{});
  const ept::MapResult whole = ept.map_range(
      0, 0, ept::kPage1G, Permissions::rw(), MemoryType::WB);
  CHECK_TRUE(whole.ok());
  CHECK_U64(whole.mappings[0].level, 3);

  const ept::MapResult sub = ept.map_range(
      0, 0, ept::kPage2M, Permissions::ro(), MemoryType::WB);
  CHECK_TRUE(sub.ok());
  CHECK_U64(sub.mappings.size(), 1);
  CHECK_U64(sub.mappings[0].level, 2);
  CHECK_TRUE(sub.plan.required());
  CHECK_TRUE(sub.plan.scope == InveptScope::SingleContext);
  CHECK_TRUE(ept.query(0, Access::Read).ok());
  CHECK_TRUE(ept.query(0, Access::Write)
                 .violation_is(EptViolationReason::WriteDenied));
  CHECK_TRUE(ept.query(ept::kPage2M, Access::Write).ok());
  CHECK_U64(ept.query(ept::kPage2M, Access::Write).level, 2);

  const ept::MapResult page = ept.map_range(
      0, 0, ept::kPage4K, Permissions::rw(), MemoryType::WB);
  CHECK_TRUE(page.ok());
  CHECK_U64(page.mappings[0].level, 1);
  CHECK_TRUE(page.plan.required());
  CHECK_TRUE(ept.query(0, Access::Write).ok());
  CHECK_TRUE(ept.query(ept::kPage4K, Access::Write)
                 .violation_is(EptViolationReason::WriteDenied));
  CHECK_U64(ept.query(ept::kPage4K, Access::Write).level, 1);

  EptPageTable relax(EptConfig{});
  CHECK_TRUE(relax.map_range(0, 0, ept::kPage2M, Permissions::ro(),
                             MemoryType::WB)
                 .ok());
  const ept::MapResult widened = relax.map_range(
      0, 0, ept::kPage2M, Permissions::rw(), MemoryType::WB);
  CHECK_TRUE(widened.ok());
  CHECK_TRUE(!widened.plan.required());
  CHECK_TRUE(relax.query(0, Access::Write).ok());

  const ept::MapResult remapped = relax.map_range(
      0, ept::kPage2M, ept::kPage2M, Permissions::rw(), MemoryType::WB);
  CHECK_TRUE(remapped.ok());
  CHECK_TRUE(remapped.plan.required());
  CHECK_TRUE(remapped.plan.scope == InveptScope::SingleContext);
}

void test_unmap() {
  EptPageTable ept(EptConfig{});
  CHECK_TRUE(ept.map_range(0, 0, ept::kPage1G, Permissions::rw(),
                           MemoryType::WB)
                 .ok());

  const ept::ChangeResult partial = ept.unmap_range(0x1000, ept::kPage4K);
  CHECK_TRUE(partial.ok());
  CHECK_TRUE(partial.plan.required());
  CHECK_TRUE(partial.plan.scope == InveptScope::SingleContext);
  CHECK_TRUE(ept.query(0x1000, Access::Read)
                 .violation_is(EptViolationReason::NotPresent));
  CHECK_TRUE(ept.query(0, Access::Read).ok());
  CHECK_TRUE(ept.query(0x2000, Access::Read).ok());

  const ept::ChangeResult full_2m = ept.unmap_range(ept::kPage2M, ept::kPage2M);
  CHECK_TRUE(full_2m.ok());
  CHECK_TRUE(full_2m.plan.required());
  CHECK_TRUE(ept.query(ept::kPage2M, Access::Read)
                 .violation_is(EptViolationReason::NotPresent));

  const ept::ChangeResult nothing =
      ept.unmap_range(0x40000000ull, ept::kPage4K);
  CHECK_TRUE(nothing.ok());
  CHECK_TRUE(!nothing.plan.required());
  CHECK_TRUE(nothing.changed_ranges.empty());

  const ept::ChangeResult bad = ept.unmap_range(0x1001, ept::kPage4K);
  CHECK_TRUE(bad.status == ept::ChangeStatus::Misaligned);
}

void test_write_protect_subrange() {
  EptPageTable ept(EptConfig{});
  CHECK_TRUE(ept.map_range(0, 0, ept::kPage2M, Permissions::rw(),
                           MemoryType::WB)
                 .ok());

  const ept::ChangeResult protect =
      ept.write_protect_range(0x1000, ept::kPage4K, true);
  CHECK_TRUE(protect.ok());
  CHECK_TRUE(protect.plan.required());
  CHECK_TRUE(protect.plan.scope == InveptScope::SingleContext);
  CHECK_TRUE(ept.is_software_wp(0x1000));
  CHECK_TRUE(!ept.is_software_wp(0x2000));
  CHECK_TRUE(ept.query(0x1000, Access::Write)
                 .violation_is(EptViolationReason::WriteDenied));
  CHECK_TRUE(ept.query(0x2000, Access::Write).ok());
  CHECK_U64(ept.query(0x1000, Access::Read).level, 1);

  const ept::ChangeResult unprotect =
      ept.write_protect_range(0x1000, ept::kPage4K, false);
  CHECK_TRUE(unprotect.ok());
  CHECK_TRUE(!unprotect.plan.required());
  CHECK_TRUE(!ept.is_software_wp(0x1000));
  CHECK_TRUE(ept.query(0x1000, Access::Write).ok());
}

void test_dirty_software() {
  EptConfig cfg;
  cfg.eptp = 0x5000;
  ept::EptManager mgr(cfg, 3);
  CHECK_TRUE(mgr.map_range(0, 0, ept::kPage2M, Permissions::rw(),
                           MemoryType::WB)
                 .ok());

  const InvalidationPlan start =
      mgr.start_dirty_log(DirtyMode::SoftwareWriteProtect, 0, ept::kPage2M);
  CHECK_TRUE(start.required());
  CHECK_TRUE(start.scope == InveptScope::SingleContext);
  CHECK_TRUE(!start.global());
  mgr.apply_invalidation(start);

  const ept::AccessResult w0 =
      mgr.guest_access(0, 0x1000, Access::Write);
  CHECK_TRUE(w0.status == EptStatus::Violation);
  CHECK_TRUE(w0.violation == EptViolationReason::WriteDenied);
  CHECK_TRUE(w0.dirty_logged);

  const ept::AccessResult w1 =
      mgr.guest_access(1, 0x5000, Access::Write);
  CHECK_TRUE(w1.status == EptStatus::Violation);
  CHECK_TRUE(w1.dirty_logged);

  const ept::AccessResult w2 =
      mgr.guest_access(2, 0x9000, Access::Write);
  CHECK_TRUE(w2.status == EptStatus::Violation);
  CHECK_TRUE(w2.dirty_logged);

  const ept::HarvestResult harvest = mgr.harvest_dirty_pages(
      DirtyMode::SoftwareWriteProtect, 0, ept::kPage2M);
  CHECK_TRUE(harvest.good());
  CHECK_U64(harvest.dirty_pages.size(), 3);
  CHECK_U64(harvest.dirty_pages[0], 0x1000);
  CHECK_U64(harvest.dirty_pages[1], 0x5000);
  CHECK_U64(harvest.dirty_pages[2], 0x9000);
  CHECK_U64(harvest.dirty_ranges.size(), 3);
  CHECK_TRUE(!harvest.plan.required());

  const ept::HarvestResult again = mgr.harvest_dirty_pages(
      DirtyMode::SoftwareWriteProtect, 0, ept::kPage2M);
  CHECK_TRUE(again.empty());

  const InvalidationPlan stop =
      mgr.stop_dirty_log(DirtyMode::SoftwareWriteProtect, 0, ept::kPage2M);
  CHECK_TRUE(!stop.required());
  CHECK_TRUE(mgr.guest_access(0, 0x1000, Access::Write).ok());
  CHECK_TRUE(mgr.guest_access(1, 0x5000, Access::Write).ok());
}

void test_dirty_software_missing_invept() {
  EptConfig cfg;
  cfg.eptp = 0x6000;
  ept::EptManager mgr(cfg, 2);
  CHECK_TRUE(mgr.map_range(0x2000, 0x8000, ept::kPage4K, Permissions::rw(),
                           MemoryType::WB)
                 .ok());

  CHECK_TRUE(mgr.guest_access(0, 0x2000, Access::Read).ok());
  CHECK_TRUE(mgr.guest_access(1, 0x2000, Access::Read).ok());
  CHECK_U64(mgr.tlb(0).size(), 1);
  CHECK_U64(mgr.tlb(1).size(), 1);

  const InvalidationPlan start =
      mgr.start_dirty_log(DirtyMode::SoftwareWriteProtect, 0x2000,
                          ept::kPage4K);
  CHECK_TRUE(start.required());
  mgr.apply_invalidation(start, 0);
  CHECK_U64(mgr.tlb(0).size(), 0);
  CHECK_U64(mgr.tlb(1).size(), 1);

  const ept::AccessResult stale =
      mgr.guest_access(1, 0x2000, Access::Write);
  CHECK_TRUE(stale.ok());
  CHECK_TRUE(stale.from_tlb);
  CHECK_TRUE(!stale.dirty_logged);

  const ept::HarvestResult missed = mgr.harvest_dirty_pages(
      DirtyMode::SoftwareWriteProtect, 0x2000, ept::kPage4K);
  CHECK_TRUE(missed.empty());

  mgr.apply_invalidation(start, 1);
  const ept::AccessResult caught =
      mgr.guest_access(1, 0x2000, Access::Write);
  CHECK_TRUE(caught.status == EptStatus::Violation);
  CHECK_TRUE(caught.dirty_logged);
  const ept::HarvestResult harvested = mgr.harvest_dirty_pages(
      DirtyMode::SoftwareWriteProtect, 0x2000, ept::kPage4K);
  CHECK_U64(harvested.dirty_pages.size(), 1);
  CHECK_U64(harvested.dirty_pages[0], 0x2000);
}

void test_dirty_hardware() {
  EptConfig cfg;
  cfg.eptp = 0x7000;
  cfg.ad_enabled = true;
  ept::EptManager mgr(cfg, 2);
  CHECK_TRUE(mgr.map_range(0, 0, ept::kPage2M, Permissions::rw(),
                           MemoryType::WB)
                 .ok());

  const InvalidationPlan start =
      mgr.start_dirty_log(DirtyMode::HardwareDirtyBit, 0, ept::kPage2M);
  CHECK_TRUE(start.required());
  CHECK_TRUE(start.scope == InveptScope::SingleContext);
  mgr.apply_invalidation(start);

  CHECK_TRUE(mgr.guest_access(0, 0x1000, Access::Write).ok());
  CHECK_TRUE(mgr.guest_access(1, 0x2000, Access::Write).ok());

  const ept::HarvestResult first = mgr.harvest_dirty_pages(
      DirtyMode::HardwareDirtyBit, 0, ept::kPage2M);
  CHECK_TRUE(first.good());
  CHECK_U64(first.dirty_pages.size(), 2);
  CHECK_U64(first.dirty_pages[0], 0x1000);
  CHECK_U64(first.dirty_pages[1], 0x2000);
  CHECK_U64(first.dirty_ranges.size(), 1);
  CHECK_U64(first.dirty_ranges[0].gpa, 0x1000);
  CHECK_U64(first.dirty_ranges[0].size, 0x2000);
  CHECK_TRUE(first.plan.required());
  CHECK_TRUE(first.plan.scope == InveptScope::SingleContext);

  CHECK_TRUE(!mgr.page_table().query(0x1000, Access::Read).dirty);
  CHECK_TRUE(!mgr.page_table().query(0x2000, Access::Read).dirty);

  // Deliberately omit the INVEPT that accompanied the D-bit clear.  The
  // stale TLB entry already believes D is set, so a subsequent write is not
  // reported and the dirty page is silently lost.
  CHECK_TRUE(mgr.guest_access(0, 0x1000, Access::Write).ok());
  const ept::HarvestResult missed = mgr.harvest_dirty_pages(
      DirtyMode::HardwareDirtyBit, 0, ept::kPage2M);
  CHECK_TRUE(missed.empty());
  CHECK_TRUE(!missed.plan.required());

  mgr.apply_invalidation(first.plan);
  CHECK_TRUE(mgr.guest_access(0, 0x1000, Access::Write).ok());
  const ept::HarvestResult second = mgr.harvest_dirty_pages(
      DirtyMode::HardwareDirtyBit, 0, ept::kPage2M);
  CHECK_U64(second.dirty_pages.size(), 1);
  CHECK_U64(second.dirty_pages[0], 0x1000);
  CHECK_TRUE(second.plan.required());
  mgr.apply_invalidation(second.plan);

  const ept::HarvestResult clean = mgr.harvest_dirty_pages(
      DirtyMode::HardwareDirtyBit, 0, ept::kPage2M);
  CHECK_TRUE(clean.empty());
  CHECK_TRUE(!clean.plan.required());
}

void test_tlb_multi_vcpu() {
  EptConfig cfg;
  cfg.eptp = 0x8000;
  ept::EptManager mgr(cfg, 3);
  CHECK_TRUE(mgr.map_range(0x1000, 0x9000, ept::kPage4K, Permissions::rw(),
                           MemoryType::WB)
                 .ok());

  for (unsigned vcpu = 0; vcpu < 3; ++vcpu) {
    CHECK_TRUE(mgr.guest_access(vcpu, 0x1000, Access::Read).ok());
  }
  CHECK_U64(mgr.tlb(0).size(), 1);
  CHECK_U64(mgr.tlb(1).size(), 1);
  CHECK_U64(mgr.tlb(2).size(), 1);

  const ept::ChangeResult restrict =
      mgr.protect_range(0x1000, ept::kPage4K, Permissions::ro());
  CHECK_TRUE(restrict.ok());
  CHECK_TRUE(restrict.plan.required());
  CHECK_TRUE(restrict.plan.scope == InveptScope::SingleContext);

  mgr.apply_invalidation(restrict.plan, 0);
  mgr.apply_invalidation(restrict.plan, 1);
  CHECK_U64(mgr.tlb(0).size(), 0);
  CHECK_U64(mgr.tlb(1).size(), 0);
  CHECK_U64(mgr.tlb(2).size(), 1);

  CHECK_TRUE(mgr.guest_access(0, 0x1000, Access::Write).status ==
             EptStatus::Violation);
  CHECK_TRUE(mgr.guest_access(1, 0x1000, Access::Write).status ==
             EptStatus::Violation);
  const ept::AccessResult stale =
      mgr.guest_access(2, 0x1000, Access::Write);
  CHECK_TRUE(stale.ok());
  CHECK_TRUE(stale.from_tlb);

  mgr.apply_invalidation(restrict.plan, 2);
  CHECK_TRUE(mgr.guest_access(2, 0x1000, Access::Write).status ==
             EptStatus::Violation);

  const ept::ChangeResult relax =
      mgr.protect_range(0x1000, ept::kPage4K, Permissions::rw());
  CHECK_TRUE(relax.ok());
  CHECK_TRUE(!relax.plan.required());
}

void test_tlb_unmap_and_global() {
  EptConfig cfg;
  cfg.eptp = 0x9000;
  ept::EptManager mgr(cfg, 1);
  CHECK_TRUE(mgr.map_range(0, 0, ept::kPage4K, Permissions::rw(),
                           MemoryType::WB)
                 .ok());
  CHECK_TRUE(mgr.guest_access(0, 0, Access::Read).ok());
  CHECK_U64(mgr.tlb(0).size(), 1);

  const ept::ChangeResult unmap = mgr.unmap_range(0, ept::kPage4K);
  CHECK_TRUE(unmap.ok());
  CHECK_TRUE(unmap.plan.required());
  const ept::AccessResult stale = mgr.guest_access(0, 0, Access::Read);
  CHECK_TRUE(stale.ok());
  CHECK_TRUE(stale.from_tlb);

  mgr.apply_invalidation(unmap.plan);
  const ept::AccessResult gone = mgr.guest_access(0, 0, Access::Read);
  CHECK_TRUE(gone.status == EptStatus::Violation);
  CHECK_TRUE(gone.violation == EptViolationReason::NotPresent);

  ept::EptTlb tlb_a(0x1000);
  ept::EptTlb tlb_b(0x2000);
  ept::TlbEntry entry;
  entry.size = ept::kPage4K;
  entry.gpa_base = 0;
  entry.hpa_base = 0;
  entry.perms = Permissions::rw();
  tlb_a.insert(entry);
  tlb_b.insert(entry);
  CHECK_U64(tlb_a.size(), 1);
  CHECK_U64(tlb_b.size(), 1);

  InvalidationPlan single;
  single.add_single(0x1000, 0, ept::kPage4K);
  tlb_a.apply(single);
  tlb_b.apply(single);
  CHECK_U64(tlb_a.size(), 0);
  CHECK_U64(tlb_b.size(), 1);

  const InvalidationPlan global = ept::make_global_invalidation_plan();
  CHECK_TRUE(global.global());
  tlb_a.apply(global);
  tlb_b.apply(global);
  CHECK_U64(tlb_a.size(), 0);
  CHECK_U64(tlb_b.size(), 0);
}

void test_tlb_hpa_remap() {
  EptConfig cfg;
  cfg.eptp = 0x9500;
  ept::EptManager mgr(cfg, 1);
  CHECK_TRUE(mgr.map_range(0, 0x1000, ept::kPage4K, Permissions::rw(),
                           MemoryType::WB)
                 .ok());
  const ept::AccessResult first = mgr.guest_access(0, 0, Access::Read);
  CHECK_TRUE(first.ok());
  CHECK_U64(first.hpa, 0x1000);
  CHECK_U64(mgr.tlb(0).size(), 1);

  const ept::MapResult remap = mgr.map_range(
      0, 0x2000, ept::kPage4K, Permissions::rw(), MemoryType::WB);
  CHECK_TRUE(remap.ok());
  CHECK_TRUE(remap.plan.required());

  const ept::AccessResult stale = mgr.guest_access(0, 0, Access::Read);
  CHECK_TRUE(stale.ok());
  CHECK_TRUE(stale.from_tlb);
  CHECK_U64(stale.hpa, 0x1000);

  mgr.apply_invalidation(remap.plan);
  const ept::AccessResult fresh = mgr.guest_access(0, 0, Access::Read);
  CHECK_TRUE(fresh.ok());
  CHECK_TRUE(!fresh.from_tlb);
  CHECK_U64(fresh.hpa, 0x2000);
}

void test_mbec_xu() {
  EptConfig cfg;
  cfg.mbec_enabled = true;
  EptPageTable ept(cfg);
  CHECK_TRUE(ept.map_range(0, 0, ept::kPage4K, Permissions::rx_supervisor(),
                           MemoryType::WB)
                 .ok());
  CHECK_TRUE(ept.query(0, Access::Execute, CpuMode::Supervisor).ok());
  CHECK_TRUE(ept.query(0, Access::Execute, CpuMode::User)
                 .violation_is(EptViolationReason::UserExecuteDenied));

  CHECK_TRUE(ept.map_range(ept::kPage4K, ept::kPage4K, ept::kPage4K,
                           Permissions::rx(), MemoryType::WB)
                 .ok());
  CHECK_TRUE(ept.query(ept::kPage4K, Access::Execute, CpuMode::User).ok());

  EptConfig no_mbec;
  no_mbec.mbec_enabled = false;
  EptPageTable plain(no_mbec);
  CHECK_TRUE(plain.map_range(0, 0, ept::kPage4K,
                             Permissions::rx_supervisor(), MemoryType::WB)
                 .ok());
  CHECK_TRUE(plain.query(0, Access::Execute, CpuMode::User).ok());
}

void test_plan_merge_and_errors() {
  InvalidationPlan plan;
  plan.add_single(0x1000, 0x1000, 0x1000);
  plan.add_single(0x1000, 0x2000, 0x1000);
  plan.add_single(0x1000, 0x4000, 0x1000);
  plan.normalize();
  CHECK_TRUE(plan.scope == InveptScope::SingleContext);
  CHECK_U64(plan.ranges.size(), 2);
  CHECK_U64(plan.ranges[0].gpa, 0x1000);
  CHECK_U64(plan.ranges[0].size, 0x2000);
  CHECK_U64(plan.ranges[1].gpa, 0x4000);

  InvalidationPlan mixed;
  mixed.add_single(0x1000, 0, ept::kPage4K);
  mixed.add_single(0x2000, 0, ept::kPage4K);
  CHECK_TRUE(mixed.global());
  CHECK_TRUE(mixed.ranges.empty());

  InvalidationPlan global;
  global.add_global();
  plan.merge(global);
  CHECK_TRUE(plan.global());

  EptPageTable ept(EptConfig{});
  CHECK_TRUE(ept.split_huge_page(0, 0).status == ept::SplitStatus::InvalidLevel);
  CHECK_TRUE(ept.split_huge_page(0, 4).status == ept::SplitStatus::InvalidLevel);
  CHECK_TRUE(ept.split_huge_page(0, 2).status == ept::SplitStatus::NotMapped);

  const ept::HarvestResult bad = ept.harvest_dirty_pages(
      DirtyMode::SoftwareWriteProtect, 0x1001, ept::kPage4K);
  CHECK_TRUE(bad.request_status == ept::ChangeStatus::Misaligned);
}

void test_huge_page_wp_cascade() {
  EptConfig cfg;
  cfg.eptp = 0xA000;
  ept::EptManager mgr(cfg, 2);
  CHECK_TRUE(mgr.map_range(0, 0, ept::kPage1G, Permissions::rw(),
                           MemoryType::WB)
                 .ok());
  CHECK_TRUE(mgr.guest_access(0, 0, Access::Read).ok());
  CHECK_U64(mgr.tlb(0).size(), 1);
  CHECK_TRUE(mgr.tlb(0).entries()[0].size == ept::kPage1G);

  const ept::ChangeResult protect =
      mgr.write_protect_range(0x1000, ept::kPage4K, true);
  CHECK_TRUE(protect.ok());
  CHECK_TRUE(protect.plan.required());
  mgr.apply_invalidation(protect.plan);

  CHECK_TRUE(mgr.guest_access(0, 0x1000, Access::Write)
                 .status == EptStatus::Violation);
  CHECK_TRUE(mgr.guest_access(0, 0x2000, Access::Write).ok());
  CHECK_TRUE(mgr.guest_access(0, ept::kPage2M, Access::Write).ok());
  CHECK_U64(mgr.page_table().query(0x1000, Access::Read).level, 1);
  CHECK_U64(mgr.page_table().query(0x2000, Access::Read).level, 1);
  CHECK_U64(mgr.page_table().query(ept::kPage2M, Access::Read).level, 2);
}

void test_split_preserves_ipat_and_emt() {
  EptConfig cfg;
  cfg.ad_enabled = true;
  cfg.map_ignore_pat = false;
  EptPageTable ept(cfg);
  CHECK_TRUE(ept.map_range(0, 0, ept::kPage2M, Permissions::rw(),
                           MemoryType::WP)
                 .ok());
  const u64* pde = ept.entry_ptr(2, 0);
  CHECK_TRUE(pde != nullptr);
  CHECK_TRUE((*pde & ept::bit::IgnorePat) == 0);
  CHECK_U64(ept::entry_emt(*pde), static_cast<unsigned>(MemoryType::WP));
  CHECK_TRUE(ept.walk(0x10, Access::Read | Access::Write).ok());

  const ept::SplitResult split = ept.split_huge_page(0x10, 1);
  CHECK_TRUE(split.ok());
  CHECK_TRUE(split.changed);
  for (u64 i = 0; i < 512; ++i) {
    const u64* entry = ept.entry_ptr(1, i * ept::kPage4K);
    CHECK_TRUE(entry != nullptr);
    if (entry == nullptr) {
      continue;
    }
    CHECK_TRUE((*entry & ept::bit::IgnorePat) == 0);
    CHECK_U64(ept::entry_emt(*entry),
              static_cast<unsigned>(MemoryType::WP));
    CHECK_TRUE((*entry & ept::bit::Accessed) != 0);
    CHECK_TRUE((*entry & ept::bit::Dirty) != 0);
    CHECK_U64(*entry & ept::bit::PhysMask4K, i * ept::kPage4K);
  }
}

void test_hardware_split_requires_invept() {
  EptConfig cfg;
  cfg.eptp = 0xB000;
  cfg.ad_enabled = true;
  ept::EptManager mgr(cfg, 1);
  CHECK_TRUE(mgr.map_range(0, 0, ept::kPage2M, Permissions::rw(),
                           MemoryType::WB)
                 .ok());

  const ept::AccessResult read = mgr.guest_access(0, 0x1000, Access::Read);
  CHECK_TRUE(read.ok());
  CHECK_U64(mgr.tlb(0).size(), 1);
  CHECK_U64(mgr.tlb(0).entries()[0].level, 2);
  CHECK_TRUE(!mgr.tlb(0).entries()[0].dirty_seen);

  const ept::SplitResult split = mgr.split_huge_page(0x1000, 1);
  CHECK_TRUE(split.ok());
  CHECK_TRUE(split.plan.required());

  // The stale 2 MiB TLB entry belongs to a page-table slot that is now a
  // non-leaf pointer.  A hardware D update cannot reach the new 4 KiB PTE.
  const ept::AccessResult stale =
      mgr.guest_access(0, 0x1000, Access::Write);
  CHECK_TRUE(stale.ok());
  CHECK_TRUE(stale.from_tlb);
  const ept::HarvestResult missed = mgr.harvest_dirty_pages(
      DirtyMode::HardwareDirtyBit, 0, ept::kPage2M);
  CHECK_TRUE(missed.empty());
  CHECK_TRUE(!missed.plan.required());

  mgr.apply_invalidation(split.plan);
  const ept::AccessResult fresh =
      mgr.guest_access(0, 0x1000, Access::Write);
  CHECK_TRUE(fresh.ok());
  CHECK_TRUE(!fresh.from_tlb);
  const ept::HarvestResult caught = mgr.harvest_dirty_pages(
      DirtyMode::HardwareDirtyBit, 0, ept::kPage2M);
  CHECK_U64(caught.dirty_pages.size(), 1);
  CHECK_U64(caught.dirty_pages[0], 0x1000);
  CHECK_TRUE(caught.plan.required());
}

}  // namespace

int main() {
  test_bit_layout();
  test_basic_map_translate();
  test_granularity();
  test_split_inheritance();
  test_misconfig();
  test_overwrite_and_subrange_split();
  test_unmap();
  test_write_protect_subrange();
  test_dirty_software();
  test_dirty_software_missing_invept();
  test_dirty_hardware();
  test_tlb_multi_vcpu();
  test_tlb_unmap_and_global();
  test_tlb_hpa_remap();
  test_mbec_xu();
  test_plan_merge_and_errors();
  test_huge_page_wp_cascade();
  test_split_preserves_ipat_and_emt();
  test_hardware_split_requires_invept();

  if (g_failures == 0) {
    std::cout << "all EPT tests passed\n";
    return 0;
  }
  std::cerr << g_failures << " EPT test(s) failed\n";
  return 1;
}
