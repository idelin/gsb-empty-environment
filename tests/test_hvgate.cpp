// SPDX-License-Identifier: MIT
// Self-contained unit tests: no external test framework.
#include <cstdint>
#include <cstdio>
#include <map>
#include <vector>

#include "hvgate/hvgate.h"

namespace {

int g_failures = 0;
int g_checks = 0;

#define EXPECT_TRUE(cond)                                                      \
  do {                                                                         \
    ++g_checks;                                                                \
    if (!(cond)) {                                                             \
      ++g_failures;                                                            \
      std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
    }                                                                          \
  } while (0)

#define EXPECT_FALSE(cond) EXPECT_TRUE(!(cond))
#define EXPECT_CODE(report, code)                                             \
  EXPECT_TRUE((report).has(hvgate::ViolationCode::code))

// Model of host physical memory at 8-byte EPT-entry granularity.
class FakePhys {
 public:
  std::uint64_t alloc_table() {
    const std::uint64_t pa = next_pa_;
    next_pa_ += 4096ull;
    storage_[pa] = 0;
    return pa;
  }

  void write(std::uint64_t pa, std::uint64_t value) { storage_[pa] = value; }
  std::uint64_t read_or_zero(std::uint64_t pa) const {
    auto it = storage_.find(pa);
    return it == storage_.end() ? 0ull : it->second;
  }

  hvgate::PhysRead8 reader() {
    return [this](std::uint64_t pa, std::uint64_t* out) {
      *out = read_or_zero(pa);
      return true;
    };
  }

 private:
  std::map<std::uint64_t, std::uint64_t> storage_;
  std::uint64_t next_pa_ = 0x100000ull;
};

// Builds a 4-level EPT in FakePhys and exposes its EPTP.
class EptBuilder {
 public:
  explicit EptBuilder(FakePhys& phys, std::uint8_t max_phyaddr_bits = 39)
      : phys_(phys), max_bits_(max_phyaddr_bits) {
    pml4_ = phys_.alloc_table();
  }

  std::uint64_t eptp() const {
    return pml4_ | hvgate::EPTP_MEM_TYPE_WB | hvgate::EPTP_WALK_LENGTH_4;
  }

  static std::uint64_t leaf(std::uint64_t hpa, bool r, bool w, bool x,
                            std::uint8_t mem_type = 6, bool large = false) {
    std::uint64_t entry = hpa;
    if (r) entry |= hvgate::EPT_R;
    if (w) entry |= hvgate::EPT_W;
    if (x) entry |= hvgate::EPT_X;
    entry |= static_cast<std::uint64_t>(mem_type) << 3;
    if (large) entry |= hvgate::EPT_LARGE_PAGE;
    return entry;
  }

  void map_4k(std::uint64_t gpa, std::uint64_t hpa, bool r, bool w, bool x,
              std::uint8_t mem_type = 6) {
    const std::uint64_t pdpt = ensure_table(pml4_, index(gpa, 39));
    const std::uint64_t pd = ensure_table(pdpt, index(gpa, 30));
    const std::uint64_t pt = ensure_table(pd, index(gpa, 21));
    phys_.write(pt + index(gpa, 12) * 8, leaf(hpa, r, w, x, mem_type));
  }

  void map_2m(std::uint64_t gpa, std::uint64_t hpa, bool r, bool w, bool x) {
    const std::uint64_t pdpt = ensure_table(pml4_, index(gpa, 39));
    const std::uint64_t pd = ensure_table(pdpt, index(gpa, 30));
    phys_.write(pd + index(gpa, 21) * 8, leaf(hpa, r, w, x, 6, true));
  }

  void map_1g(std::uint64_t gpa, std::uint64_t hpa, bool r, bool w, bool x) {
    const std::uint64_t pdpt = ensure_table(pml4_, index(gpa, 39));
    phys_.write(pdpt + index(gpa, 30) * 8, leaf(hpa, r, w, x, 6, true));
  }

  void write_pte(std::uint64_t gpa, std::uint64_t raw) {
    const std::uint64_t pdpt = ensure_table(pml4_, index(gpa, 39));
    const std::uint64_t pd = ensure_table(pdpt, index(gpa, 30));
    const std::uint64_t pt = ensure_table(pd, index(gpa, 21));
    phys_.write(pt + index(gpa, 12) * 8, raw);
  }

 private:
  static std::uint64_t index(std::uint64_t addr, unsigned shift) {
    return (addr >> shift) & 0x1FFull;
  }

  std::uint64_t ensure_table(std::uint64_t parent, std::uint64_t slot) {
    const std::uint64_t entry_pa = parent + slot * 8;
    std::uint64_t entry = phys_.read_or_zero(entry_pa);
    if ((entry & hvgate::EPT_R) == 0) {
      const std::uint64_t table = phys_.alloc_table();
      entry = table | hvgate::EPT_R;
      phys_.write(entry_pa, entry);
      return table;
    }
    return entry & ((1ull << max_bits_) - 1ull) & ~0xFFFull;
  }

  FakePhys& phys_;
  std::uint8_t max_bits_;
  std::uint64_t pml4_;
};

hvgate::VmxCapabilities make_caps() {
  hvgate::VmxCapabilities caps;
  caps.max_phyaddr_bits = 39;
  caps.ept_ad_supported = false;
  return caps;
}

hvgate::VmcsSnapshot make_snapshot(std::uint64_t eptp) {
  hvgate::VmcsSnapshot snap;
  snap.primary_proc_ctls =
      hvgate::CPU_USE_MSR_BITMAPS | hvgate::CPU_USE_IO_BITMAPS |
      hvgate::CPU_ACTIVATE_SECONDARY | hvgate::CPU_INVD_EXITING;
  snap.secondary_proc_ctls =
      hvgate::CPU2_ENABLE_EPT | hvgate::CPU2_WBINVD_EXITING;
  snap.vmexit_ctls = hvgate::EXIT_HOST_ADDR_SPACE_SIZE;
  snap.eptp = eptp;
  snap.vpid = 1;
  snap.msr_bitmap_pa = 0x200000ull;
  snap.io_bitmap_a_pa = 0x201000ull;
  snap.io_bitmap_b_pa = 0x202000ull;
  return snap;
}

hvgate::GatePolicy make_policy() {
  hvgate::GatePolicy policy = hvgate::GatePolicy::strict_default();
  policy.protected_ranges = {
      {0x400000ull, 0x400FFFull, hvgate::ProtectedKind::HypervisorMemory},
      {0x500000ull, 0x500FFFull, hvgate::ProtectedKind::VmcsRegion},
      {0x200000ull, 0x200FFFull, hvgate::ProtectedKind::MsrBitmapPage},
      {0x201000ull, 0x202FFFull, hvgate::ProtectedKind::IoBitmapPage},
  };
  policy.authorized_mmio = {{0x600000ull, 0x6FFFFFull}};
  return policy;
}

void clear_msr_bit(std::uint8_t* msr, std::uint32_t msr_id, bool write) {
  const bool high = msr_id >= 0xC0000000u;
  const std::uint32_t local = high ? msr_id - 0xC0000000u : msr_id;
  const std::size_t base =
      write ? (high ? 3072u : 2048u) : (high ? 1024u : 0u);
  const std::size_t bit_index = base * 8u + local;
  msr[bit_index / 8u] &= static_cast<std::uint8_t>(
      ~(1u << static_cast<unsigned>(bit_index % 8u)));
}

void clear_io_bit(std::uint8_t* io, std::uint16_t port) {
  io[port / 8u] &= static_cast<std::uint8_t>(
      ~(1u << static_cast<unsigned>(port % 8u)));
}

} // namespace

// ---------------------------------------------------------------------------
// Tests.
// ---------------------------------------------------------------------------

static void test_valid_full_configuration() {
  FakePhys phys;
  EptBuilder builder(phys);
  builder.map_4k(0x000000ull, 0x600000ull, true, true, true);
  builder.map_4k(0x001000ull, 0x601000ull, true, false, true);
  builder.map_2m(0x200000ull, 0x6200000ull, true, true, false);

  auto caps = make_caps();
  auto snap = make_snapshot(builder.eptp());
  auto policy = make_policy();

  std::vector<std::uint8_t> msr(hvgate::MSR_BITMAP_SIZE, 0xFF);
  std::vector<std::uint8_t> io(hvgate::IO_BITMAP_SIZE, 0xFF);

  hvgate::SharedPageRegistry registry;
  auto report = hvgate::run_prelaunch_gate(
      snap, caps, policy, phys.reader(), msr.data(), msr.size(), io.data(),
      io.size(), &registry, 1);
  EXPECT_TRUE(report.ok());
}

static void test_ept_w_without_r_misconfig() {
  FakePhys phys;
  EptBuilder builder(phys);
  builder.write_pte(0x000000ull, 0x600000ull | hvgate::EPT_W);

  auto caps = make_caps();
  auto snap = make_snapshot(builder.eptp());
  auto policy = make_policy();

  hvgate::Report report =
      hvgate::audit_ept(snap, caps, policy, phys.reader(), nullptr, 1,
                        nullptr);
  EXPECT_CODE(report, EptMisconfigWWithoutR);
}

static void test_large_page_covers_vmcs_page() {
  FakePhys phys;
  EptBuilder builder(phys);
  // 2 MiB page at 0x600000-0x7FFFFF (2 MiB aligned); the VMCS region
  // 0x7FF000-0x800FFF straddles the large-page end, so the page only
  // partially covers the protected region.
  builder.map_2m(0x000000ull, 0x600000ull, true, true, true);

  auto caps = make_caps();
  auto snap = make_snapshot(builder.eptp());
  auto policy = make_policy();
  policy.protected_ranges.clear();
  policy.protected_ranges.push_back(
      {0x7FF000ull, 0x800FFFull, hvgate::ProtectedKind::VmcsRegion});

  hvgate::Report report =
      hvgate::audit_ept(snap, caps, policy, phys.reader(), nullptr, 1,
                        nullptr);
  EXPECT_CODE(report, EptLargePageCrossesBoundary);
}

static void test_cross_vm_writable_alias() {
  FakePhys phys;
  EptBuilder builder_a(phys);
  EptBuilder builder_b(phys);
  builder_a.map_4k(0x000000ull, 0x600000ull, true, true, true);
  builder_b.map_4k(0x000000ull, 0x600000ull, true, true, true);

  auto caps = make_caps();
  auto policy = make_policy();
  hvgate::SharedPageRegistry registry;

  auto snap_a = make_snapshot(builder_a.eptp());
  auto snap_b = make_snapshot(builder_b.eptp());
  hvgate::Report first =
      hvgate::audit_ept(snap_a, caps, policy, phys.reader(), &registry, 1,
                        nullptr);
  EXPECT_TRUE(first.ok());
  hvgate::Report second =
      hvgate::audit_ept(snap_b, caps, policy, phys.reader(), &registry, 2,
                        nullptr);
  EXPECT_CODE(second, EptCrossVmWritableAlias);

  // Read-only sharing by a third VM must be allowed.
  EptBuilder builder_c(phys);
  builder_c.map_4k(0x000000ull, 0x600000ull, true, false, true);
  hvgate::SharedPageRegistry ro_registry;
  auto snap_c = make_snapshot(builder_c.eptp());
  hvgate::Report ro =
      hvgate::audit_ept(snap_c, caps, policy, phys.reader(), &ro_registry, 3,
                        nullptr);
  EXPECT_TRUE(ro.ok());
}

static void test_lstar_write_not_intercepted() {
  auto policy = hvgate::GatePolicy::strict_default();
  std::vector<std::uint8_t> msr(hvgate::MSR_BITMAP_SIZE, 0xFF);
  clear_msr_bit(msr.data(), hvgate::MSR_IA32_LSTAR, true);

  hvgate::Report report = hvgate::audit_msr_bitmap(
      msr.data(), msr.size(), policy);
  EXPECT_CODE(report, MsrWriteNotIntercepted);
}

static void test_pci_config_port_passthrough() {
  auto policy = hvgate::GatePolicy::strict_default();
  std::vector<std::uint8_t> io(hvgate::IO_BITMAP_SIZE, 0xFF);
  clear_io_bit(io.data(), 0xCF8);

  hvgate::Report report =
      hvgate::audit_io_bitmap(io.data(), io.size(), policy);
  EXPECT_CODE(report, IoPortNotIntercepted);
}

static void test_vmcs_mandatory_controls() {
  auto caps = make_caps();
  auto policy = make_policy();
  auto snap = make_snapshot(0);
  snap.primary_proc_ctls &= ~hvgate::CPU_USE_MSR_BITMAPS;
  snap.secondary_proc_ctls &= ~hvgate::CPU2_ENABLE_EPT;

  hvgate::Report report = hvgate::audit_vmcs(snap, caps, policy);
  EXPECT_CODE(report, VmcsMissingMandatoryControl);
}

static void test_vmcs_true_ctls_masks() {
  auto caps = make_caps();
  caps.primary.must_be_zero = 0x00000001u;
  caps.primary.must_be_one = hvgate::CPU_ACTIVATE_SECONDARY;
  auto policy = make_policy();
  auto snap = make_snapshot(0);
  snap.primary_proc_ctls |= 0x00000001u;

  hvgate::Report report = hvgate::audit_vmcs(snap, caps, policy);
  EXPECT_CODE(report, VmcsIllegalPrimaryBits);
}

static void test_eptp_checks() {
  auto caps = make_caps();
  auto policy = make_policy();
  auto snap = make_snapshot(0);

  snap.eptp = hvgate::EPTP_WALK_LENGTH_4; // UC memory type.
  hvgate::Report bad_type = hvgate::audit_vmcs(snap, caps, policy);
  EXPECT_CODE(bad_type, VmcsEptpIllegalMemoryType);

  snap.eptp = hvgate::EPTP_MEM_TYPE_WB | (1ull << 3); // walk length 2.
  hvgate::Report bad_walk = hvgate::audit_vmcs(snap, caps, policy);
  EXPECT_CODE(bad_walk, VmcsEptpIllegalWalkLength);

  snap.eptp = hvgate::EPTP_MEM_TYPE_WB | hvgate::EPTP_WALK_LENGTH_4 |
              (1ull << 40);
  hvgate::Report high_bit = hvgate::audit_vmcs(snap, caps, policy);
  EXPECT_CODE(high_bit, VmcsEptpAddrBeyondMaxphyaddr);
}

static void test_illegal_ept_memory_type_and_reserved() {
  FakePhys phys;
  EptBuilder builder(phys);
  builder.map_4k(0x000000ull, 0x600000ull, true, true, true, 2);

  auto caps = make_caps();
  auto snap = make_snapshot(builder.eptp());
  auto policy = make_policy();

  hvgate::Report type_report =
      hvgate::audit_ept(snap, caps, policy, phys.reader(), nullptr, 1,
                        nullptr);
  EXPECT_CODE(type_report, EptIllegalMemoryType);

  FakePhys phys2;
  EptBuilder builder2(phys2);
  builder2.map_4k(0x000000ull, 0x600000ull, true, true, true);
  builder2.write_pte(0x000000ull,
                     0x600000ull | hvgate::EPT_R | hvgate::EPT_W |
                         hvgate::EPT_X | (6ull << 3) |
                         hvgate::EPT_LARGE_PAGE);
  auto snap2 = make_snapshot(builder2.eptp());
  hvgate::Report reserved_report =
      hvgate::audit_ept(snap2, caps, policy, phys2.reader(), nullptr, 1,
                        nullptr);
  EXPECT_CODE(reserved_report, EptReservedBitSet);
}

static void test_1gb_page_and_interval_merge() {
  FakePhys phys;
  EptBuilder builder(phys);
  builder.map_1g(0x00000000ull, 0x80000000ull, true, true, true);

  auto caps = make_caps();
  auto snap = make_snapshot(builder.eptp());
  auto policy = make_policy();
  policy.authorized_mmio = {{0x80000000ull, 0x803FFFFFull}};
  std::vector<hvgate::EptMapping> mappings;

  hvgate::Report report =
      hvgate::audit_ept(snap, caps, policy, phys.reader(), nullptr, 1,
                        &mappings);
  EXPECT_TRUE(report.ok());
  EXPECT_TRUE(mappings.size() == 1);
  EXPECT_TRUE(mappings[0].gpa_last == (1ull << 30) - 1ull);
}

static void test_bitmap_size_guards() {
  auto policy = hvgate::GatePolicy::strict_default();
  std::vector<std::uint8_t> small(16, 0xFF);
  hvgate::Report msr =
      hvgate::audit_msr_bitmap(small.data(), small.size(), policy);
  EXPECT_CODE(msr, MsrBitmapSizeInvalid);
  hvgate::Report io =
      hvgate::audit_io_bitmap(small.data(), small.size(), policy);
  EXPECT_CODE(io, IoBitmapSizeInvalid);
}

static void test_unrestricted_guest_forbidden() {
  auto caps = make_caps();
  auto policy = make_policy();
  auto snap = make_snapshot(0);
  snap.secondary_proc_ctls |= hvgate::CPU2_UNRESTRICTED_GUEST;

  hvgate::Report report = hvgate::audit_vmcs(snap, caps, policy);
  EXPECT_CODE(report, VmcsForbiddenControlSet);
}

static void test_cr0_fixed_violation() {
  auto caps = make_caps();
  caps.cr0_fixed0 = 0x80000001ull; // PG and PE must be 1.
  auto policy = make_policy();
  auto snap = make_snapshot(0);
  snap.cr0_guest.mask = 0;
  snap.cr0_guest.read_shadow = 0;

  hvgate::Report report = hvgate::audit_vmcs(snap, caps, policy);
  EXPECT_CODE(report, VmcsCr0FixedViolation);
}

static void test_unauthorized_mmio_when_enforced() {
  FakePhys phys;
  EptBuilder builder(phys);
  builder.map_4k(0x000000ull, 0x900000ull, true, true, true);

  auto caps = make_caps();
  auto snap = make_snapshot(builder.eptp());
  auto policy = make_policy();
  policy.enforce_authorized_phys = true;

  hvgate::Report report =
      hvgate::audit_ept(snap, caps, policy, phys.reader(), nullptr, 1,
                        nullptr);
  EXPECT_CODE(report, EptUnauthorizedMmio);
}

static void test_protected_4k_mapping_rejected() {
  FakePhys phys;
  EptBuilder builder(phys);
  // Direct 4 KiB mapping onto the hypervisor protected page.
  builder.map_4k(0x000000ull, 0x400000ull, true, true, true);

  auto caps = make_caps();
  auto snap = make_snapshot(builder.eptp());
  auto policy = make_policy();

  hvgate::Report report =
      hvgate::audit_ept(snap, caps, policy, phys.reader(), nullptr, 1,
                        nullptr);
  EXPECT_CODE(report, EptProtectedMapping);
}

static void test_eptp_non_wb_rejected() {
  auto caps = make_caps();
  auto policy = make_policy();
  auto snap = make_snapshot(0);
  snap.eptp = hvgate::EPTP_WALK_LENGTH_4; // memory type 0 = UC.

  hvgate::Report report = hvgate::audit_vmcs(snap, caps, policy);
  EXPECT_CODE(report, VmcsEptpIllegalMemoryType);
}

int main() {
  test_valid_full_configuration();
  test_ept_w_without_r_misconfig();
  test_large_page_covers_vmcs_page();
  test_cross_vm_writable_alias();
  test_lstar_write_not_intercepted();
  test_pci_config_port_passthrough();
  test_vmcs_mandatory_controls();
  test_vmcs_true_ctls_masks();
  test_eptp_checks();
  test_illegal_ept_memory_type_and_reserved();
  test_1gb_page_and_interval_merge();
  test_bitmap_size_guards();
  test_unrestricted_guest_forbidden();
  test_cr0_fixed_violation();
  test_unauthorized_mmio_when_enforced();
  test_protected_4k_mapping_rejected();
  test_eptp_non_wb_rejected();

  std::printf("hvgate tests: %d checks, %d failures\n", g_checks,
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
