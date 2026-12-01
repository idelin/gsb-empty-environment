// Unit tests for the ept_verifier library.
//
// Covers the acceptance scenarios from the task:
//   * compliant 4-level EPT with MBEC-valid kernel/user pages;
//   * R=0,W=1 illegal combination rejection;
//   * 2 MiB large page vs 4 KiB sub-page HPA alias collision (W^X bypass);
//   * host IOMMU/APIC MMIO range mapping rejection;
//   * unaligned 1 GiB large page rejection;
// plus PML5, cross-tenant aliasing, SPP mask policy, reserved-bit and
// non-leaf memory-type checks, raw page parsing and configuration knobs.

#include "ept_verifier/ept_verifier.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace eptv;

namespace {

using Page = std::array<std::uint8_t, kTablePageBytes>;
using u64 = std::uint64_t;
using u32 = std::uint32_t;

int g_checks = 0;
int g_failures = 0;

void check_true(const char* expression, bool condition, int line) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::fprintf(stderr, "  [FAIL] %s:%d CHECK(%s)\n", __FILE__, line,
                 expression);
  }
}

template <typename Actual, typename Expected>
void check_equal(const char* actual_expr, const char* expected_expr,
                 const Actual& actual, const Expected& expected, int line) {
  ++g_checks;
  if (!(actual == expected)) {
    ++g_failures;
    std::fprintf(stderr, "  [FAIL] %s:%d CHECK_EQ(%s, %s)\n", __FILE__, line,
                 actual_expr, expected_expr);
  }
}

#define CHECK(condition) check_true(#condition, static_cast<bool>(condition), __LINE__)
#define CHECK_EQ(actual, expected) \
  check_equal(#actual, #expected, (actual), (expected), __LINE__)

void put_entry(Page& page, std::size_t index, u64 raw) {
  for (unsigned byte = 0; byte < 8U; ++byte) {
    page[index * 8U + byte] =
        static_cast<std::uint8_t>((raw >> (8U * byte)) & 0xFFULL);
  }
}

u64 get_entry(const Page& page, std::size_t index) {
  u64 raw = 0;
  for (unsigned byte = 0; byte < 8U; ++byte) {
    raw |= static_cast<u64>(page[index * 8U + byte]) << (8U * byte);
  }
  return raw;
}

// Build a raw EPT entry: permission/flag bits, 3-bit memory type at bits
// 5:3 and the physical address field (HPA bits at their natural positions).
u64 make_entry(u64 flag_bits, unsigned memory_type, u64 hpa,
               u64 extra_bits = 0) {
  return flag_bits | (static_cast<u64>(memory_type) << 3) | hpa | extra_bits;
}

u64 directory_entry(u64 child_table_hpa) {
  return make_entry(kBitR | kBitW | kBitX, 0U, child_table_hpa);
}

// Minimal wired 4-level EPT chain:
//   root[0] -> PDPT ; PDPT[0] -> PD ; PD[0] -> PT.
// Test cases overwrite entries / add extra entries before install().
struct FourLevelChain {
  std::shared_ptr<MemoryPageSource> source =
      std::make_shared<MemoryPageSource>();
  Page root{};
  Page pdpt{};
  Page pd{};
  Page pt{};

  static constexpr u64 root_hpa = 0x00100000ULL;
  static constexpr u64 pdpt_hpa = 0x00101000ULL;
  static constexpr u64 pd_hpa = 0x00102000ULL;
  static constexpr u64 pt_hpa = 0x00103000ULL;

  void wire_path() {
    put_entry(root, 0, directory_entry(pdpt_hpa));
    put_entry(pdpt, 0, directory_entry(pd_hpa));
    put_entry(pd, 0, directory_entry(pt_hpa));
  }

  void install() {
    CHECK(source->add_page(root_hpa, root.data(), kTablePageBytes));
    CHECK(source->add_page(pdpt_hpa, pdpt.data(), kTablePageBytes));
    CHECK(source->add_page(pd_hpa, pd.data(), kTablePageBytes));
    CHECK(source->add_page(pt_hpa, pt.data(), kTablePageBytes));
  }

  TenantEpt tenant(u32 id = 1, Level root_level = Level::Pml4) const {
    TenantEpt result;
    result.tenant_id = id;
    result.root_level = root_level;
    result.root_hpa = root_hpa;
    result.pages = source;
    return result;
  }
};

PolicyConfig strict_config() {
  return PolicyConfig{};  // all checks on, default APIC/IOAPIC/IOMMU ranges
}

void print_report(const AuditReport& report) {
  for (const Issue& issue : report.issues) {
    std::fprintf(stdout, "    [%s] %s: %s\n",
                 issue.severity == Severity::Error ? "ERROR" : "WARN ",
                 issue.code_name.c_str(), issue.message.c_str());
  }
}

// ---------------------------------------------------------------------------
// 1. Compliant 4-level EPT with MBEC-valid kernel/user pages
// ---------------------------------------------------------------------------
void test_compliant_four_level_mbec() {
  FourLevelChain chain;
  chain.wire_path();

  // PT leaves under PD[0] (GPA 0 .. 2 MiB), 4 KiB slots.
  put_entry(chain.pt, 0,
            make_entry(kBitR | kBitX, 6U, 0x00200000ULL));  // kernel code R-X
  put_entry(chain.pt, 1,
            make_entry(kBitR | kBitW, 6U, 0x00201000ULL));  // kernel data R-W
  put_entry(chain.pt, 2,
            make_entry(kBitR | kBitXu, 6U, 0x00202000ULL));  // user code R-XU
  put_entry(chain.pt, 3,
            make_entry(kBitR | kBitW, 6U, 0x00203000ULL));  // user data R-W

  // PD[1] = aligned 2 MiB kernel code page (GPA 0x200000 -> HPA 0x400000).
  put_entry(chain.pd, 1,
            make_entry(kBitR | kBitX | kBitPs, 6U, 0x00400000ULL));

  chain.install();
  AuditReport report = audit_tenant(chain.tenant(1), strict_config());

  if (!report.ok()) {
    print_report(report);
  }
  CHECK(report.ok());
  CHECK_EQ(report.mappings.size(), std::size_t{5});
  CHECK_EQ(report.pages_walked, std::size_t{4});
  CHECK(!report.has_code(IssueCode::KernelWritableExecutable));
  CHECK(!report.has_code(IssueCode::UserWritableUserExecutable));
  CHECK(!report.has_code(IssueCode::ProtectedRangeMapped));
  CHECK(!report.has_code(IssueCode::HpaAliasWxConflict));

  // Decoded field sanity on the MBEC user-code mapping.
  bool found_user_code = false;
  for (const Mapping& mapping : report.mappings) {
    if (mapping.gpa_base == 0x2000U) {
      found_user_code = true;
      CHECK(mapping.r);
      CHECK(!mapping.w);
      CHECK(!mapping.x);
      CHECK(mapping.xu);
      CHECK_EQ(mapping.memory_type, 6U);
      CHECK_EQ(mapping.size, kPageSize4K);
    }
  }
  CHECK(found_user_code);
}

// ---------------------------------------------------------------------------
// 2. R=0, W=1 illegal combination
// ---------------------------------------------------------------------------
void test_r0_w1_rejected() {
  FourLevelChain chain;
  chain.wire_path();
  put_entry(chain.pt, 0, make_entry(kBitW, 6U, 0x00200000ULL));
  chain.install();

  AuditReport report = audit_tenant(chain.tenant(1), strict_config());
  CHECK(report.has_code(IssueCode::IllegalR0W1));
  CHECK(!report.ok());
  CHECK_EQ(report.count_code(IssueCode::IllegalR0W1), std::size_t{1});
  CHECK_EQ(report.mappings.size(), std::size_t{0});

  // Same violation detected by standalone raw-page parsing.
  Page page{};
  put_entry(page, 7, make_entry(kBitW, 0U, 0x00300000ULL));
  PageParseResult parsed =
      parse_ept_page(page.data(), page.size(), Level::Pt, 0x00103000ULL);
  CHECK(parsed.length_valid);
  CHECK(!parsed.issues.empty());
  bool found = false;
  for (const Issue& issue : parsed.issues) {
    if (issue.code == IssueCode::IllegalR0W1 && issue.entry_index == 7U) {
      found = true;
    }
  }
  CHECK(found);
}

// ---------------------------------------------------------------------------
// 3. 2 MiB large page vs 4 KiB sub-page HPA alias collision (W^X bypass)
// ---------------------------------------------------------------------------
void test_2m_4k_alias_wx_collision() {
  FourLevelChain chain;
  put_entry(chain.root, 0, directory_entry(FourLevelChain::pdpt_hpa));
  put_entry(chain.pdpt, 0, directory_entry(FourLevelChain::pd_hpa));

  // PD[0]: 2 MiB read-execute large page: GPA [0, 0x200000) -> HPA
  // [0x200000, 0x400000), R-X.
  put_entry(chain.pd, 0,
            make_entry(kBitR | kBitX | kBitPs, 6U, 0x00200000ULL));
  // PD[1]: table pointer to PT covering GPA [0x200000, 0x400000).
  put_entry(chain.pd, 1, directory_entry(FourLevelChain::pt_hpa));
  // PT[0]: 4 KiB read-write alias of HPA frame 0x201000 (inside the 2 MiB
  // region), at the distinct GPA 0x200000.
  put_entry(chain.pt, 0,
            make_entry(kBitR | kBitW, 6U, 0x00201000ULL));
  chain.install();

  AuditReport report = audit_tenant(chain.tenant(1), strict_config());
  if (!report.has_code(IssueCode::HpaAliasWxConflict)) {
    print_report(report);
  }
  CHECK(report.has_code(IssueCode::HpaAliasWxConflict));
  CHECK(!report.ok());
  CHECK_EQ(report.mappings.size(), std::size_t{2});
  CHECK_EQ(report.count_code(IssueCode::HpaAliasWxConflict), std::size_t{1});

  const Issue* alias = report.first_issue(IssueCode::HpaAliasWxConflict);
  CHECK(alias != nullptr);
  if (alias != nullptr) {
    CHECK(alias->message.find("W^X") != std::string::npos);
    CHECK(alias->hpa == 0x00201000ULL || alias->hpa == 0x00200000ULL);
  }
}

// Identical-rights aliases (e.g. shared read-only pages) must be accepted.
void test_identical_rights_alias_allowed() {
  auto make_ro_chain = [](u32 tenant_id) {
    FourLevelChain chain;
    chain.wire_path();
    put_entry(chain.pt, 0,
              make_entry(kBitR | kBitX, 6U, 0x00200000ULL));
    chain.install();
    return chain.tenant(tenant_id);
  };

  TenantEpt first = make_ro_chain(1);
  TenantEpt second = make_ro_chain(2);
  AuditReport report = audit_all(std::vector<TenantEpt>{first, second},
                                 strict_config());
  CHECK(report.ok());
  CHECK_EQ(report.mappings.size(), std::size_t{2});
  CHECK(!report.has_code(IssueCode::HpaAliasWxConflict));
  CHECK(!report.has_code(IssueCode::HpaAliasRightsMismatch));

  // A single tenant tree with one mapping has no alias audit finding.
  AuditReport solo = audit_tenant(first, strict_config());
  CHECK(solo.ok());
}

// ---------------------------------------------------------------------------
// 4. Host IOMMU / APIC MMIO mapping interception
// ---------------------------------------------------------------------------
void test_host_mmio_ranges_blocked() {
  FourLevelChain chain;
  chain.wire_path();
  put_entry(chain.pt, 0,
            make_entry(kBitR | kBitW, 0U, kIntelVtdIommuBase));  // IOMMU CSR
  put_entry(chain.pt, 1, make_entry(kBitR, 0U, kLocalApicBase));    // APIC
  put_entry(chain.pt, 2,
            make_entry(kBitR | kBitW, 0U, kIoApicBase));           // IOAPIC
  chain.install();

  AuditReport report = audit_tenant(chain.tenant(1), strict_config());
  if (!report.has_code(IssueCode::ProtectedRangeMapped)) {
    print_report(report);
  }
  CHECK(report.has_code(IssueCode::ProtectedRangeMapped));
  CHECK(!report.ok());
  CHECK_EQ(report.count_code(IssueCode::ProtectedRangeMapped),
           std::size_t{3});

  const Issue* iommu = report.first_issue(IssueCode::ProtectedRangeMapped);
  CHECK(iommu != nullptr);
  if (iommu != nullptr) {
    CHECK(iommu->message.find("IOMMU") != std::string::npos);
    CHECK_EQ(iommu->hpa, kIntelVtdIommuBase);
  }
  bool mentions_apic = false;
  for (const Issue* issue : report.all_with_code(
           IssueCode::ProtectedRangeMapped)) {
    if (issue->message.find("APIC") != std::string::npos) {
      mentions_apic = true;
    }
  }
  CHECK(mentions_apic);

  // A platform-specific host-reserved range supplied by the VMM is enforced.
  FourLevelChain custom;
  custom.wire_path();
  put_entry(custom.pd, 1,
            make_entry(kBitR | kBitW | kBitPs, 6U, 0x90000000ULL));
  custom.install();
  PolicyConfig config;
  config.protected_ranges = {
      MemoryRange{0x90000000ULL, kPageSize2M, "hypervisor-reserved-RAM"}};
  AuditReport custom_report = audit_tenant(custom.tenant(3), config);
  CHECK(custom_report.has_code(IssueCode::ProtectedRangeMapped));
  const Issue* custom_issue =
      custom_report.first_issue(IssueCode::ProtectedRangeMapped);
  CHECK(custom_issue != nullptr);
  if (custom_issue != nullptr) {
    CHECK(custom_issue->message.find("hypervisor-reserved-RAM") !=
          std::string::npos);
  }
}

// ---------------------------------------------------------------------------
// 5. Unaligned 1 GiB (and 2 MiB) large page rejection
// ---------------------------------------------------------------------------
void test_unaligned_1gb_rejected() {
  FourLevelChain chain;
  put_entry(chain.root, 0, directory_entry(FourLevelChain::pdpt_hpa));
  chain.install();
  // PDPT[0]: PS=1, 1 GiB leaf but bit 12 of the address field is set, so the
  // base is not 1 GiB aligned.
  put_entry(chain.pdpt, 0,
            make_entry(kBitR | kBitW | kBitX | kBitPs, 6U, 1ULL << 12));
  // Re-install the PDPT page (source copied the earlier zero page).
  CHECK(chain.source->add_page(FourLevelChain::pdpt_hpa, chain.pdpt.data(),
                               kTablePageBytes));

  AuditReport report = audit_tenant(chain.tenant(1), strict_config());
  if (!report.has_code(IssueCode::LargePageMisaligned)) {
    print_report(report);
  }
  CHECK(report.has_code(IssueCode::LargePageMisaligned));
  CHECK(!report.ok());
  CHECK_EQ(report.mappings.size(), std::size_t{0});
  const Issue* issue = report.first_issue(IssueCode::LargePageMisaligned);
  CHECK(issue != nullptr);
  if (issue != nullptr) {
    CHECK(issue->message.find("1 GiB") != std::string::npos);
  }
}

void test_unaligned_2m_rejected() {
  FourLevelChain chain;
  chain.wire_path();
  // PD[0]: PS=1 2 MiB leaf with address bit 20 set (inside the 2 MiB offset).
  put_entry(chain.pd, 0,
            make_entry(kBitR | kBitX | kBitPs, 6U, 1ULL << 20));
  chain.install();

  AuditReport report = audit_tenant(chain.tenant(1), strict_config());
  CHECK(report.has_code(IssueCode::LargePageMisaligned));
  CHECK(!report.ok());
  CHECK_EQ(report.mappings.size(), std::size_t{0});
}

// A correctly aligned 1 GiB page is accepted.
void test_aligned_1gb_accepted() {
  FourLevelChain chain;
  put_entry(chain.root, 0, directory_entry(FourLevelChain::pdpt_hpa));
  chain.install();
  put_entry(chain.pdpt, 0,
            make_entry(kBitR | kBitX | kBitPs, 6U, 0x40000000ULL));
  CHECK(chain.source->add_page(FourLevelChain::pdpt_hpa, chain.pdpt.data(),
                             kTablePageBytes));

  AuditReport report = audit_tenant(chain.tenant(1), strict_config());
  if (!report.ok()) {
    print_report(report);
  }
  CHECK(report.ok());
  CHECK_EQ(report.mappings.size(), std::size_t{1});
  CHECK_EQ(report.mappings[0].size, kPageSize1G);
  CHECK_EQ(report.mappings[0].hpa_base, 0x40000000ULL);
}

// ---------------------------------------------------------------------------
// 6. MBEC / W^X policy
// ---------------------------------------------------------------------------
void test_mbec_wx_policy() {
  FourLevelChain chain;
  chain.wire_path();
  put_entry(chain.pt, 0,
            make_entry(kBitR | kBitW | kBitX, 6U, 0x00200000ULL));  // kernel W+X
  put_entry(chain.pt, 1,
            make_entry(kBitR | kBitW | kBitXu, 6U, 0x00201000ULL));  // user W+XU
  put_entry(chain.pt, 2,
            make_entry(kBitR | kBitX, 6U, 0x00202000ULL));  // clean kernel code
  chain.install();

  AuditReport report = audit_tenant(chain.tenant(1), strict_config());
  CHECK(report.has_code(IssueCode::KernelWritableExecutable));
  CHECK(report.has_code(IssueCode::UserWritableUserExecutable));
  CHECK(!report.ok());
  CHECK_EQ(report.count_code(IssueCode::KernelWritableExecutable),
           std::size_t{1});
  CHECK_EQ(report.count_code(IssueCode::UserWritableUserExecutable),
           std::size_t{1});

  // With MBEC disabled, a lone XU bit is a warning (hardware ignores it).
  FourLevelChain mbec_off;
  mbec_off.wire_path();
  put_entry(mbec_off.pt, 0,
            make_entry(kBitR | kBitXu, 6U, 0x00200000ULL));
  mbec_off.install();
  PolicyConfig no_mbec = strict_config();
  no_mbec.mbec_enabled = false;
  AuditReport off_report = audit_tenant(mbec_off.tenant(1), no_mbec);
  CHECK(off_report.has_code(IssueCode::XuWithoutMbec));
  CHECK(off_report.ok());  // warning only
  CHECK(!off_report.has_code(IssueCode::UserWritableUserExecutable));
}

// ---------------------------------------------------------------------------
// 7. SPP 128-byte mask W=0 precondition
// ---------------------------------------------------------------------------
void test_spp_mask_policy() {
  auto spp_provider = std::make_shared<InMemorySppProvider>();
  SppMask mask{};
  mask.bytes[0] = 0x01;  // slot 0 (first 32-byte sub-region) writable
  mask.bytes[17] = 0xFF;
  spp_provider->set(1, 0x00000000ULL, mask);  // PT[0] GPA base is 0

  FourLevelChain chain;
  chain.wire_path();
  // SPP + W=0 + R=1: the mask is authoritative -> compliant.
  put_entry(chain.pt, 0,
            make_entry(kBitR | kBitSpp, 6U, 0x00200000ULL));
  // SPP + W=1: mask must not take effect on a writable page -> rejected.
  put_entry(chain.pt, 1,
            make_entry(kBitR | kBitW | kBitSpp, 6U, 0x00201000ULL));
  // SPP + W=0 but no mask supplied -> warning only.
  put_entry(chain.pt, 2,
            make_entry(kBitR | kBitSpp, 6U, 0x00202000ULL));
  chain.install();

  TenantEpt tenant = chain.tenant(1);
  tenant.spp = spp_provider;
  AuditReport report = audit_tenant(tenant, strict_config());
  if (!report.has_code(IssueCode::SppMaskOnWritablePage)) {
    print_report(report);
  }
  CHECK(report.has_code(IssueCode::SppMaskOnWritablePage));
  CHECK(report.has_code(IssueCode::SppMaskMissing));
  CHECK(!report.ok());  // the W=1 SPP entry is an error

  const Issue* spp_bad =
      report.first_issue(IssueCode::SppMaskOnWritablePage);
  CHECK(spp_bad != nullptr);
  if (spp_bad != nullptr) {
    CHECK(spp_bad->gpa == 0x1000ULL);  // PT[1] GPA slot
  }

  // Mask model semantics.
  CHECK(mask.allows_write(0));
  CHECK(mask.allows_write(17));
  CHECK(!mask.allows_write(1));
  CHECK(!mask.allows_write(128));  // out of range
  CHECK_EQ(mask.writable_slot_count(), std::size_t{2});

  // When every SPP page has a mask and W=0, the audit is clean.
  auto full_provider = std::make_shared<InMemorySppProvider>();
  SppMask empty_mask{};
  full_provider->set(2, 0x00000000ULL, mask);
  full_provider->set(2, 0x001000ULL, empty_mask);
  full_provider->set(2, 0x002000ULL, empty_mask);
  FourLevelChain clean;
  clean.wire_path();
  put_entry(clean.pt, 0, make_entry(kBitR | kBitSpp, 6U, 0x00200000ULL));
  put_entry(clean.pt, 1, make_entry(kBitR | kBitSpp, 6U, 0x00201000ULL));
  put_entry(clean.pt, 2, make_entry(kBitR | kBitSpp, 6U, 0x00202000ULL));
  clean.install();
  TenantEpt clean_tenant = clean.tenant(2);
  clean_tenant.spp = full_provider;
  AuditReport clean_report = audit_tenant(clean_tenant, strict_config());
  if (!clean_report.ok()) {
    print_report(clean_report);
  }
  CHECK(clean_report.ok());
  CHECK_EQ(clean_report.count_code(IssueCode::SppMaskMissing),
           std::size_t{0});
}

// SPP on a 2 MiB leaf is unsupported.
void test_spp_on_large_page_rejected() {
  FourLevelChain chain;
  chain.wire_path();
  put_entry(chain.pd, 1,
            make_entry(kBitR | kBitX | kBitPs | kBitSpp, 6U, 0x00400000ULL));
  chain.install();
  AuditReport report = audit_tenant(chain.tenant(1), strict_config());
  CHECK(report.has_code(IssueCode::SppOnUnsupportedEntry));
  CHECK(!report.ok());
}

// ---------------------------------------------------------------------------
// 8. 5-level EPT (PML5 root) support
// ---------------------------------------------------------------------------
void test_pml5_root_supported() {
  Page pml5{};
  Page pml4{};
  Page pdpt{};
  Page pd{};
  Page pt{};
  constexpr u64 pml5_hpa = 0x00100000ULL;
  constexpr u64 pml4_hpa = 0x00101000ULL;
  constexpr u64 pdpt_hpa = 0x00102000ULL;
  constexpr u64 pd_hpa = 0x00103000ULL;
  constexpr u64 pt_hpa = 0x00104000ULL;

  put_entry(pml5, 0, directory_entry(pml4_hpa));
  put_entry(pml4, 0, directory_entry(pdpt_hpa));
  put_entry(pdpt, 0, directory_entry(pd_hpa));
  put_entry(pd, 0, directory_entry(pt_hpa));
  put_entry(pt, 0, make_entry(kBitR | kBitX, 6U, 0x00200000ULL));

  auto source = std::make_shared<MemoryPageSource>();
  CHECK(source->add_page(pml5_hpa, pml5.data(), kTablePageBytes));
  CHECK(source->add_page(pml4_hpa, pml4.data(), kTablePageBytes));
  CHECK(source->add_page(pdpt_hpa, pdpt.data(), kTablePageBytes));
  CHECK(source->add_page(pd_hpa, pd.data(), kTablePageBytes));
  CHECK(source->add_page(pt_hpa, pt.data(), kTablePageBytes));

  TenantEpt tenant;
  tenant.tenant_id = 5;
  tenant.root_level = Level::Pml5;
  tenant.root_hpa = pml5_hpa;
  tenant.pages = source;

  AuditReport report = audit_tenant(tenant, strict_config());
  if (!report.ok()) {
    print_report(report);
  }
  CHECK(report.ok());
  CHECK_EQ(report.pages_walked, std::size_t{5});
  CHECK_EQ(report.mappings.size(), std::size_t{1});
  CHECK_EQ(report.mappings[0].gpa_base, 0ULL);
  CHECK_EQ(report.mappings[0].hpa_base, 0x00200000ULL);
}

// ---------------------------------------------------------------------------
// 9. Cross-tenant alias detection
// ---------------------------------------------------------------------------
void test_cross_tenant_alias() {
  auto build_tenant = [](u32 id, u64 leaf_flags) {
    FourLevelChain chain;
    chain.wire_path();
    put_entry(chain.pt, 0, make_entry(leaf_flags, 6U, 0x00200000ULL));
    chain.install();
    return chain.tenant(id);
  };

  TenantEpt exec_tenant = build_tenant(10, kBitR | kBitX);
  TenantEpt write_tenant = build_tenant(11, kBitR | kBitW);

  AuditReport report =
      audit_all(std::vector<TenantEpt>{exec_tenant, write_tenant},
                strict_config());
  CHECK(report.has_code(IssueCode::HpaAliasWxConflict));
  CHECK(!report.ok());
  const Issue* alias = report.first_issue(IssueCode::HpaAliasWxConflict);
  CHECK(alias != nullptr);
  if (alias != nullptr) {
    CHECK(alias->message.find("tenant=10") != std::string::npos);
    CHECK(alias->message.find("tenant=11") != std::string::npos);
  }
}

// ---------------------------------------------------------------------------
// 10. Raw page parsing, reserved bits and non-leaf memory types
// ---------------------------------------------------------------------------
void test_parse_raw_page_and_reserved_bits() {
  Page page{};
  put_entry(page, 0, make_entry(kBitR | kBitW | kBitX, 6U, 0x00200000ULL));
  put_entry(page, 1, 0);
  put_entry(page, 2,
            make_entry(kBitR | kBitX | kBitXu | kBitSpp | kBitSve, 6U,
                       0x00300000ULL));
  put_entry(page, 3, make_entry(kBitR | kBitW | kBitSpp, 6U, 0x00400000ULL));

  PageParseResult parsed =
      parse_ept_page(page.data(), page.size(), Level::Pt, 0x00103000ULL);
  CHECK(parsed.length_valid);
  CHECK_EQ(parsed.entries[0].raw, get_entry(page, 0));
  CHECK(parsed.entries[0].r);
  CHECK(parsed.entries[0].w);
  CHECK(parsed.entries[0].x);
  CHECK_EQ(parsed.entries[0].memory_type, 6U);
  CHECK_EQ(parsed.entries[0].address_field, 0x00200000ULL);
  CHECK(!parsed.entries[1].present);
  CHECK(parsed.entries[2].xu);
  CHECK(parsed.entries[2].spp);
  CHECK(parsed.entries[2].sve);
  // Bit 61 is the architecturally defined SPP bit, not a reserved bit.
  bool reserved_for_spp_entry = false;
  for (const Issue& issue : parsed.issues) {
    if (issue.code == IssueCode::ReservedBitsSet && issue.entry_index == 3U) {
      reserved_for_spp_entry = true;
    }
  }
  CHECK(!reserved_for_spp_entry);

  // Truncated / null inputs.
  PageParseResult short_page =
      parse_ept_page(page.data(), 128U, Level::Pt);
  CHECK(!short_page.length_valid);
  CHECK(short_page.has_code(IssueCode::TruncatedPage));
  PageParseResult null_page =
      parse_ept_page(nullptr, kTablePageBytes, Level::Pt);
  CHECK(!null_page.length_valid);
  CHECK(null_page.has_code(IssueCode::TruncatedPage));

  // Reserved bits 11 and 62 must be rejected.
  Page reserved{};
  put_entry(reserved, 0,
            make_entry(kBitR | kBitW | kBitX, 6U, 0x00200000ULL,
                       1ULL << 11));
  put_entry(reserved, 1,
            make_entry(kBitR | kBitW | kBitX, 6U, 0x00200000ULL,
                       1ULL << 62));
  PageParseResult reserved_parsed =
      parse_ept_page(reserved.data(), reserved.size(), Level::Pt);
  CHECK(reserved_parsed.has_code(IssueCode::ReservedBitsSet));
  CHECK_EQ(reserved_parsed.count_code(IssueCode::ReservedBitsSet),
           std::size_t{2});

  // Non-leaf PML4 entry with a nonzero MT field is rejected.
  Page directory{};
  put_entry(directory, 0,
            make_entry(kBitR | kBitW | kBitX, 3U, 0x00200000ULL));
  PageParseResult dir_parsed =
      parse_ept_page(directory.data(), directory.size(), Level::Pml4);
  CHECK(dir_parsed.has_code(IssueCode::NonLeafMemoryTypeSet));
}

// ---------------------------------------------------------------------------
// 11. Missing pages / null source
// ---------------------------------------------------------------------------
void test_missing_page_reporting() {
  TenantEpt empty;
  empty.tenant_id = 9;
  empty.root_hpa = 0x00005000ULL;
  empty.pages = std::make_shared<MemoryPageSource>();
  AuditReport empty_report = audit_tenant(empty, strict_config());
  CHECK(empty_report.has_code(IssueCode::PageUnavailable));
  CHECK(!empty_report.ok());

  Page root{};
  put_entry(root, 0, directory_entry(0x00999000ULL));  // child never supplied
  auto source = std::make_shared<MemoryPageSource>();
  CHECK(source->add_page(0x00100000ULL, root.data(), kTablePageBytes));
  TenantEpt broken;
  broken.tenant_id = 9;
  broken.root_hpa = 0x00100000ULL;
  broken.pages = source;
  AuditReport broken_report = audit_tenant(broken, strict_config());
  CHECK(broken_report.has_code(IssueCode::PageUnavailable));
  CHECK_EQ(broken_report.pages_walked, std::size_t{1});
}

// ---------------------------------------------------------------------------
// 12. Configuration knobs for alias policy
// ---------------------------------------------------------------------------
void test_alias_policy_config() {
  FourLevelChain chain;
  chain.wire_path();
  put_entry(chain.pt, 0, make_entry(kBitR, 6U, 0x00200000ULL));        // R-only
  put_entry(chain.pt, 1, make_entry(kBitR | kBitW, 6U, 0x00200000ULL));  // R-W alias
  chain.install();

  AuditReport strict = audit_tenant(chain.tenant(1), strict_config());
  CHECK(strict.has_code(IssueCode::HpaAliasRightsMismatch));
  CHECK(!strict.has_code(IssueCode::HpaAliasWxConflict));
  CHECK(!strict.ok());

  PolicyConfig warn_only = strict_config();
  warn_only.reject_any_alias_rights_mismatch = false;
  AuditReport warn_report = audit_tenant(chain.tenant(1), warn_only);
  CHECK(warn_report.has_code(IssueCode::HpaAliasRightsMismatch));
  CHECK(warn_report.ok());  // mismatch downgraded to warning

  PolicyConfig off = strict_config();
  off.check_alias_conflicts = false;
  AuditReport off_report = audit_tenant(chain.tenant(1), off);
  CHECK(!off_report.has_code(IssueCode::HpaAliasRightsMismatch));
  CHECK(off_report.ok());
}

// ---------------------------------------------------------------------------
// 13. MemoryRange interval helpers
// ---------------------------------------------------------------------------
void test_memory_range_helpers() {
  MemoryRange apic{kLocalApicBase, kPageSize4K, "apic"};
  CHECK(apic.contains(kLocalApicBase));
  CHECK(apic.contains(kLocalApicBase + 0xFFFU));
  CHECK(!apic.contains(kLocalApicBase + kPageSize4K));
  CHECK(apic.overlaps(kLocalApicBase + 0xF00U, 0x200U));
  CHECK(!apic.overlaps(kLocalApicBase + kPageSize4K, kPageSize4K));
  CHECK(apic.overlaps(kLocalApicBase - 0x100U, 0x200U));
  CHECK_EQ(default_protected_ranges().size(), std::size_t{3});
}

void run_test(const char* name, void (*fn)()) {
  const int before = g_failures;
  std::printf("[RUN ] %s\n", name);
  fn();
  std::printf("[%s] %s\n", g_failures == before ? "PASS" : "FAIL", name);
}

}  // namespace

int main() {
  run_test("compliant_4level_mbec", test_compliant_four_level_mbec);
  run_test("r0_w1_rejected", test_r0_w1_rejected);
  run_test("2m_4k_alias_wx_collision", test_2m_4k_alias_wx_collision);
  run_test("identical_rights_alias_allowed", test_identical_rights_alias_allowed);
  run_test("host_mmio_ranges_blocked", test_host_mmio_ranges_blocked);
  run_test("unaligned_1gb_rejected", test_unaligned_1gb_rejected);
  run_test("unaligned_2m_rejected", test_unaligned_2m_rejected);
  run_test("aligned_1gb_accepted", test_aligned_1gb_accepted);
  run_test("mbec_wx_policy", test_mbec_wx_policy);
  run_test("spp_mask_policy", test_spp_mask_policy);
  run_test("spp_on_large_page_rejected", test_spp_on_large_page_rejected);
  run_test("pml5_root_supported", test_pml5_root_supported);
  run_test("cross_tenant_alias", test_cross_tenant_alias);
  run_test("parse_raw_page_and_reserved_bits", test_parse_raw_page_and_reserved_bits);
  run_test("missing_page_reporting", test_missing_page_reporting);
  run_test("alias_policy_config", test_alias_policy_config);
  run_test("memory_range_helpers", test_memory_range_helpers);

  std::printf("\n==== ept_verifier tests: %d checks, %d failures ====\n",
               g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
