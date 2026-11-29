#include "riscv_hv_audit/riscv_hv_audit.hpp"

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

using riscv_hv::AuditCode;
using riscv_hv::AuditConfig;
using riscv_hv::AuditReport;
using riscv_hv::GuestSpec;
using riscv_hv::Hgatp;
using riscv_hv::Pbmt;
using riscv_hv::PhysMemory;
using riscv_hv::PhysRange;
using riscv_hv::Vsatp;

constexpr std::uint64_t kPpnMask = (std::uint64_t{1} << 44U) - 1U;
constexpr std::uint64_t kPteV = std::uint64_t{1} << 0U;
constexpr std::uint64_t kPteR = std::uint64_t{1} << 1U;
constexpr std::uint64_t kPteW = std::uint64_t{1} << 2U;
constexpr std::uint64_t kPteX = std::uint64_t{1} << 3U;
constexpr std::uint64_t kPteU = std::uint64_t{1} << 4U;
constexpr std::uint64_t kPteA = std::uint64_t{1} << 6U;
constexpr std::uint64_t kPteD = std::uint64_t{1} << 7U;
constexpr std::uint64_t kPtePbmtShift = 61U;

int g_failures = 0;

void check_impl(bool condition, const char* expression, int line) {
  if (!condition) {
    std::fprintf(stderr, "CHECK failed at line %d: %s\n", line, expression);
    ++g_failures;
  }
}

#define CHECK(condition) check_impl((condition), #condition, __LINE__)

struct TestMemory {
  std::uint64_t next_ppn = 0x1000U;
  std::map<std::uint64_t, std::uint64_t> words;

  static bool read_cb(void* context, std::uint64_t address,
                      std::uint64_t* value) {
    auto* memory = static_cast<TestMemory*>(context);
    const auto it = memory->words.find(address);
    *value = (it == memory->words.end()) ? 0U : it->second;
    return true;
  }

  [[nodiscard]] PhysMemory view() {
    PhysMemory memory;
    memory.context = this;
    memory.read = &TestMemory::read_cb;
    return memory;
  }

  void store(std::uint64_t address, std::uint64_t value) {
    words[address] = value;
  }
};

[[nodiscard]] std::uint64_t pte_nonleaf(std::uint64_t ppn) {
  return ((ppn & kPpnMask) << 10U) | kPteV;
}

[[nodiscard]] std::uint64_t pte_leaf(std::uint64_t ppn, bool r, bool w, bool x,
                                     bool u, Pbmt pbmt) {
  std::uint64_t raw = ((ppn & kPpnMask) << 10U) | kPteV | kPteA | kPteD;
  if (r) {
    raw |= kPteR;
  }
  if (w) {
    raw |= kPteW;
  }
  if (x) {
    raw |= kPteX;
  }
  if (u) {
    raw |= kPteU;
  }
  const std::uint64_t pbmt_value =
      static_cast<std::uint64_t>(static_cast<std::uint8_t>(pbmt));
  raw |= (pbmt_value & 0x3U) << kPtePbmtShift;
  return raw;
}

[[nodiscard]] std::uint64_t make_vsatp(std::uint8_t mode, std::uint16_t asid,
                                       std::uint64_t ppn) {
  return (static_cast<std::uint64_t>(mode) & 0xFU) << 60U |
         (static_cast<std::uint64_t>(asid) & 0xFFFFU) << 44U |
         (ppn & kPpnMask);
}

[[nodiscard]] std::uint64_t make_hgatp(std::uint8_t mode, std::uint16_t vmid,
                                       std::uint64_t ppn) {
  return (static_cast<std::uint64_t>(mode) & 0xFU) << 60U |
         (static_cast<std::uint64_t>(vmid) & 0x3FFFU) << 44U |
         (ppn & kPpnMask);
}

class Builder {
 public:
  Builder(TestMemory& memory, std::uint8_t mode, bool g_stage)
      : memory_(&memory),
        top_(mode == 10U ? 4U : 3U),
        g_stage_(g_stage),
        root_ppn_(0U) {
    const std::uint64_t pages = g_stage_ ? 4U : 1U;
    root_ppn_ = alloc_pages(pages, pages);
  }

  [[nodiscard]] std::uint64_t root_ppn() const { return root_ppn_; }

  void map(std::uint64_t address, std::uint64_t pa, bool r, bool w, bool x,
           bool u, Pbmt pbmt, std::uint8_t leaf_level) {
    const std::uint64_t table = table_for(address, leaf_level);
    const std::uint64_t index = entry_index(address, leaf_level);
    write_entry(table, index, pte_leaf(pa >> 12U, r, w, x, u, pbmt));
  }

  void overwrite(std::uint64_t address, std::uint8_t leaf_level,
                 std::uint64_t raw) {
    const std::uint64_t table = table_for(address, leaf_level);
    const std::uint64_t index = entry_index(address, leaf_level);
    write_entry(table, index, raw);
  }

  void write_entry(std::uint64_t table_ppn, std::uint64_t index,
                   std::uint64_t raw) {
    memory_->store((table_ppn << 12U) + index * 8U, raw);
  }

 private:
  [[nodiscard]] std::uint64_t alloc_pages(std::uint64_t pages,
                                          std::uint64_t alignment) {
    std::uint64_t ppn = memory_->next_ppn;
    const std::uint64_t remainder = ppn % alignment;
    if (remainder != 0U) {
      ppn += alignment - remainder;
    }
    memory_->next_ppn = ppn + pages;
    return ppn;
  }

  [[nodiscard]] std::uint64_t shift_for(std::uint8_t level) const {
    return 12U + 9U * static_cast<std::uint64_t>(level);
  }

  [[nodiscard]] std::uint64_t mask_for(std::uint8_t level) const {
    return (g_stage_ && level == top_) ? 0x7FFU : 0x1FFU;
  }

  [[nodiscard]] std::uint64_t entry_index(std::uint64_t address,
                                          std::uint8_t level) const {
    return (address >> shift_for(level)) & mask_for(level);
  }

  [[nodiscard]] std::uint64_t get_child(std::uint64_t table_ppn,
                                        std::uint64_t index) {
    const auto key = std::make_pair(table_ppn, index);
    const auto it = children_.find(key);
    if (it != children_.end()) {
      return it->second;
    }
    const std::uint64_t child = alloc_pages(1U, 1U);
    children_.emplace(key, child);
    write_entry(table_ppn, index, pte_nonleaf(child));
    return child;
  }

  [[nodiscard]] std::uint64_t table_for(std::uint64_t address,
                                        std::uint8_t leaf_level) {
    std::uint64_t table = root_ppn_;
    for (std::uint8_t level = top_; level > leaf_level; --level) {
      table = get_child(table, entry_index(address, level));
    }
    return table;
  }

  TestMemory* memory_;
  std::uint8_t top_;
  bool g_stage_;
  std::uint64_t root_ppn_;
  std::map<std::pair<std::uint64_t, std::uint64_t>, std::uint64_t> children_;
};

struct MappingSpec {
  std::uint64_t va = 0;
  std::uint64_t gpa = 0;
  std::uint64_t hpa = 0;
  std::uint8_t level = 0;
  bool vs_r = false;
  bool vs_w = false;
  bool vs_x = false;
  bool vs_u = false;
  bool g_r = false;
  bool g_w = false;
  bool g_x = false;
  bool g_u = false;
  Pbmt vs_pbmt = Pbmt::Pma;
  Pbmt g_pbmt = Pbmt::Pma;
};

[[nodiscard]] MappingSpec mapping(std::uint64_t va, std::uint64_t gpa,
                                  std::uint64_t hpa, std::uint8_t level,
                                  bool vs_r, bool vs_w, bool vs_x, bool vs_u,
                                  bool g_r, bool g_w, bool g_x, bool g_u,
                                  Pbmt vs_pbmt = Pbmt::Pma,
                                  Pbmt g_pbmt = Pbmt::Pma) {
  MappingSpec spec;
  spec.va = va;
  spec.gpa = gpa;
  spec.hpa = hpa;
  spec.level = level;
  spec.vs_r = vs_r;
  spec.vs_w = vs_w;
  spec.vs_x = vs_x;
  spec.vs_u = vs_u;
  spec.g_r = g_r;
  spec.g_w = g_w;
  spec.g_x = g_x;
  spec.g_u = g_u;
  spec.vs_pbmt = vs_pbmt;
  spec.g_pbmt = g_pbmt;
  return spec;
}

struct GuestBuild {
  Builder vs;
  Builder g;
  std::uint16_t vmid = 0;
};

[[nodiscard]] GuestBuild build_guest(TestMemory& memory, std::uint16_t vmid,
                                     std::uint8_t mode,
                                     const std::vector<MappingSpec>& mappings) {
  GuestBuild build{Builder(memory, mode, false), Builder(memory, mode, true),
                   vmid};
  for (const MappingSpec& item : mappings) {
    build.vs.map(item.va, item.gpa, item.vs_r, item.vs_w, item.vs_x, item.vs_u,
                 item.vs_pbmt, item.level);
    build.g.map(item.gpa, item.hpa, item.g_r, item.g_w, item.g_x, item.g_u,
                item.g_pbmt, item.level);
  }
  return build;
}

[[nodiscard]] GuestSpec guest_spec(const GuestBuild& build,
                                   const std::string& label,
                                   std::uint8_t mode = 9U) {
  GuestSpec guest;
  guest.vsatp = make_vsatp(mode, build.vmid, build.vs.root_ppn());
  guest.hgatp = make_hgatp(mode, build.vmid, build.g.root_ppn());
  guest.label = label;
  return guest;
}

[[nodiscard]] std::vector<MappingSpec> legal_mappings(std::uint64_t hpa_arena) {
  const std::uint64_t gpa = 0x0000000040000000U;
  return {
      mapping(0x0000000000400000U, gpa + 0x0000U, hpa_arena + 0x0000U, 0U,
              true, false, true, false, true, false, true, true),
      mapping(0x0000000000800000U, gpa + 0x1000U, hpa_arena + 0x1000U, 0U,
              true, true, false, false, true, true, false, true),
      mapping(0x0000000000C00000U, gpa + 0x2000U, hpa_arena + 0x2000U, 0U,
              true, true, false, true, true, true, false, true),
      mapping(0x0000000001000000U, gpa + 0x3000U, hpa_arena + 0x3000U, 0U,
              true, false, true, true, true, false, true, true),
      mapping(0x0000000020000000U, 0x0000000060000000U, hpa_arena + 0x200000U,
              1U, true, false, true, false, true, false, true, true),
  };
}

[[nodiscard]] AuditConfig legal_config() {
  AuditConfig config;
  config.pmp_protected.push_back(PhysRange{0x00000000F0000000U, 0x00001000U});
  config.ram_regions.push_back(PhysRange{0x0000000080000000U, 0x00010000U});
  config.ram_regions.push_back(PhysRange{0x0000000100000000U, 0x00010000U});
  return config;
}

void test_csr_decoding_and_range_helpers() {
  const Vsatp vsatp = riscv_hv::decode_vsatp(
      make_vsatp(9U, 0x1234U, 0x0000000000012345U));
  CHECK(vsatp.mode == 9U);
  CHECK(vsatp.asid == 0x1234U);
  CHECK(vsatp.ppn == 0x12345U);

  const Hgatp hgatp = riscv_hv::decode_hgatp(
      make_hgatp(10U, 0x2345U, 0x0000000000024680U));
  CHECK(hgatp.mode == 10U);
  CHECK(hgatp.vmid == 0x2345U);
  CHECK(hgatp.ppn == 0x24680U);
  CHECK(hgatp.root_is_16k_aligned());

  CHECK(riscv_hv::range_end(PhysRange{0x1000U, 0x1000U}) == 0x2000U);
  CHECK(riscv_hv::ranges_overlap(PhysRange{0x1000U, 0x1000U},
                                 PhysRange{0x1800U, 0x1000U}));
  CHECK(!riscv_hv::ranges_overlap(PhysRange{0x1000U, 0x1000U},
                                  PhysRange{0x2000U, 0x1000U}));
}

void test_legal_sv48_dual_stage_and_multi_vmid() {
  TestMemory memory;
  const GuestBuild guest1 = build_guest(memory, 1U, 9U, legal_mappings(0x80000000U));
  const GuestBuild guest2 =
      build_guest(memory, 2U, 9U, legal_mappings(0x100000000U));
  const AuditConfig config = legal_config();
  const PhysMemory view = memory.view();

  const AuditReport single =
      riscv_hv::audit_guest(guest_spec(guest1, "linux-vm1"), view, config);
  CHECK(single.ok());
  CHECK(single.findings.empty());

  const std::vector<GuestSpec> guests = {
      guest_spec(guest1, "linux-vm1"), guest_spec(guest2, "linux-vm2")};
  const AuditReport multiple = riscv_hv::audit_guests(guests, view, config);
  CHECK(multiple.ok());
  CHECK(multiple.findings.empty());
}

void test_legal_sv57_dual_stage() {
  TestMemory memory;
  const std::vector<MappingSpec> mappings = {
      mapping(0x0000000000400000U, 0x0000000040000000U, 0x0000000080000000U,
              0U, true, false, true, false, true, false, true, true)};
  const GuestBuild guest = build_guest(memory, 3U, 10U, mappings);
  const AuditReport report = riscv_hv::audit_guest(
      guest_spec(guest, "sv57-vm", 10U), memory.view(), legal_config());
  CHECK(report.ok());
  CHECK(report.findings.empty());
}

void test_hgatp_alignment_and_reserved_bits() {
  TestMemory memory;
  const GuestBuild build = build_guest(memory, 4U, 9U, legal_mappings(0x80000000U));
  const AuditConfig config = legal_config();
  GuestSpec guest = guest_spec(build, "bad-hgatp");

  const Hgatp decoded = riscv_hv::decode_hgatp(guest.hgatp);
  guest.hgatp = make_hgatp(9U, decoded.vmid, decoded.ppn | 0x1U);
  const AuditReport misaligned =
      riscv_hv::audit_guest(guest, memory.view(), config);
  CHECK(misaligned.has(AuditCode::HgatpRootMisaligned));
  CHECK(!misaligned.ok());

  guest.hgatp = make_hgatp(9U, decoded.vmid, decoded.ppn) |
                (std::uint64_t{1} << 58U);
  const AuditReport reserved =
      riscv_hv::audit_guest(guest, memory.view(), config);
  CHECK(reserved.has(AuditCode::HgatpReservedBitsNonzero));
  CHECK(!reserved.ok());
}

void test_illegal_pte_and_large_page_alignment() {
  TestMemory memory;
  const std::vector<MappingSpec> mappings = {
      mapping(0x0000000000400000U, 0x0000000040000000U, 0x0000000080000000U,
              0U, true, false, true, false, true, false, true, true),
      mapping(0x0000000020000000U, 0x0000000060000000U, 0x00000000A0000000U,
              1U, true, false, true, false, true, false, true, true)};
  GuestBuild build = build_guest(memory, 5U, 9U, mappings);
  const AuditConfig config = legal_config();

  build.vs.overwrite(0x0000000000400000U, 0U,
                     ((0x0000000040000000U >> 12U) << 10U) | kPteV | kPteW);
  const AuditReport write_only =
      riscv_hv::audit_guest(guest_spec(build, "write-only"), memory.view(),
                            config);
  CHECK(write_only.has(AuditCode::PteWriteWithoutRead));

  const std::uint64_t misaligned_ppn = (0x0000000060000000U >> 12U) + 1U;
  build.vs.overwrite(0x0000000020000000U, 1U,
                     pte_leaf(misaligned_ppn, true, false, true, false,
                              Pbmt::Pma));
  const AuditReport large_page =
      riscv_hv::audit_guest(guest_spec(build, "misaligned-large"), memory.view(),
                            config);
  CHECK(large_page.has(AuditCode::LargePageMisaligned));
}

void test_pbmt_rules() {
  TestMemory memory;
  const std::vector<MappingSpec> mappings = {
      mapping(0x0000000000400000U, 0x0000000040000000U, 0x0000000080000000U,
              0U, true, false, true, false, true, false, true, true)};
  GuestBuild build = build_guest(memory, 6U, 9U, mappings);
  const AuditConfig config = legal_config();
  const std::uint64_t gpa_ppn = 0x0000000040000000U >> 12U;

  build.vs.overwrite(0x0000000000400000U, 0U,
                     pte_leaf(gpa_ppn, true, false, true, false, Pbmt::Io));
  const AuditReport io_exec =
      riscv_hv::audit_guest(guest_spec(build, "io-exec"), memory.view(), config);
  CHECK(io_exec.has(AuditCode::IoLeafExecutable));

  build.vs.overwrite(0x0000000000400000U, 0U,
                     pte_leaf(gpa_ppn, true, false, true, false,
                              Pbmt::Reserved));
  const AuditReport reserved =
      riscv_hv::audit_guest(guest_spec(build, "pbmt-reserved"), memory.view(),
                            config);
  CHECK(reserved.has(AuditCode::PbmtReserved));

  build.vs.overwrite(0x0000000000400000U, 0U,
                     pte_leaf(gpa_ppn, true, false, false, false, Pbmt::Io));
  const AuditReport io_ram =
      riscv_hv::audit_guest(guest_spec(build, "io-ram"), memory.view(), config);
  CHECK(io_ram.has(AuditCode::IoMappedToRam));

  build.vs.overwrite(0x0000000000400000U, 0U,
                     pte_leaf(gpa_ppn, true, false, true, false, Pbmt::Pma));
  build.g.overwrite(0x0000000040000000U, 0U,
                    pte_leaf(0x0000000080000000U >> 12U, true, false, true,
                             true, Pbmt::Io));
  const AuditReport g_io_exec =
      riscv_hv::audit_guest(guest_spec(build, "g-io-exec"), memory.view(),
                            config);
  CHECK(g_io_exec.has(AuditCode::IoLeafExecutable));
  CHECK(g_io_exec.has(AuditCode::IoMappedToRam));
}

void test_pmp_large_page_overlap() {
  TestMemory memory;
  const std::vector<MappingSpec> mappings = {
      mapping(0x0000000040000000U, 0x00000000C0000000U, 0x00000000C0000000U,
              2U, true, false, true, false, true, false, true, true)};
  const GuestBuild build = build_guest(memory, 7U, 9U, mappings);
  AuditConfig config;
  config.pmp_protected.push_back(
      PhysRange{0x00000000F0000000U, 0x0000000000001000U});

  const AuditReport report =
      riscv_hv::audit_guest(guest_spec(build, "pmp-page"), memory.view(), config);
  CHECK(report.has(AuditCode::PmpProtectedOverlap));
  CHECK(!report.ok());
}

void test_joint_wx_and_privilege_alias() {
  TestMemory memory;
  const std::vector<MappingSpec> wx_mappings = {
      mapping(0x0000000000400000U, 0x0000000040000000U, 0x0000000080000000U,
              0U, true, false, true, false, true, false, true, true)};
  GuestBuild wx_build = build_guest(memory, 8U, 9U, wx_mappings);
  const std::uint64_t gpa_ppn = 0x0000000040000000U >> 12U;
  const std::uint64_t hpa_ppn = 0x0000000080000000U >> 12U;
  wx_build.vs.overwrite(0x0000000000400000U, 0U,
                        pte_leaf(gpa_ppn, true, true, true, false, Pbmt::Pma));
  wx_build.g.overwrite(0x0000000040000000U, 0U,
                       pte_leaf(hpa_ppn, true, true, true, true, Pbmt::Pma));
  const AuditReport wx_report = riscv_hv::audit_guest(
      guest_spec(wx_build, "wx"), memory.view(), legal_config());
  CHECK(wx_report.has(AuditCode::JointWriteExecute));

  const std::vector<MappingSpec> alias_mappings = {
      mapping(0x0000000000400000U, 0x0000000040000000U, 0x0000000080000000U,
              0U, true, false, true, false, true, false, true, true),
      mapping(0x0000000000800000U, 0x0000000040001000U, 0x0000000080000000U,
              0U, true, true, false, true, true, true, false, true)};
  const GuestBuild alias_build =
      build_guest(memory, 9U, 9U, alias_mappings);
  const AuditReport alias_report = riscv_hv::audit_guest(
      guest_spec(alias_build, "ret2usr"), memory.view(), legal_config());
  CHECK(alias_report.has(AuditCode::KernelExecUserWritableAlias));
  CHECK(alias_report.has(AuditCode::UserWritableKernelExecAlias));
}

void test_gstage_user_reserved_and_nonleaf_rules() {
  TestMemory memory;
  const std::vector<MappingSpec> mappings = {
      mapping(0x0000000000400000U, 0x0000000040000000U, 0x0000000080000000U,
              0U, true, false, false, false, true, false, false, true)};
  GuestBuild build = build_guest(memory, 10U, 9U, mappings);
  const AuditConfig config = legal_config();
  const std::uint64_t hpa_ppn = 0x0000000080000000U >> 12U;

  build.g.overwrite(0x0000000040000000U, 0U,
                    pte_leaf(hpa_ppn, true, false, false, false, Pbmt::Pma));
  const AuditReport user_clear = riscv_hv::audit_guest(
      guest_spec(build, "g-user-clear"), memory.view(), config);
  CHECK(user_clear.has(AuditCode::GstageLeafUserClear));

  std::uint64_t reserved_leaf =
      pte_leaf(hpa_ppn, true, false, false, true, Pbmt::Pma);
  reserved_leaf |= std::uint64_t{1} << 54U;
  build.g.overwrite(0x0000000040000000U, 0U, reserved_leaf);
  const AuditReport reserved = riscv_hv::audit_guest(
      guest_spec(build, "pte-reserved"), memory.view(), config);
  CHECK(reserved.has(AuditCode::PteReservedBitsNonzero));

  build.g.overwrite(0x0000000040000000U, 0U,
                    pte_nonleaf(0x0000000000002000U) | kPteA);
  const AuditReport nonleaf = riscv_hv::audit_guest(
      guest_spec(build, "nonleaf"), memory.view(), config);
  CHECK(nonleaf.has(AuditCode::NonLeafInvalid));
}

void test_cross_vmid_shared_writable_hpa() {
  TestMemory memory;
  const GuestBuild guest1 = build_guest(memory, 11U, 9U, legal_mappings(0x80000000U));
  const GuestBuild guest2 = build_guest(memory, 12U, 9U, legal_mappings(0x80000000U));
  const std::vector<GuestSpec> guests = {
      guest_spec(guest1, "vm11"), guest_spec(guest2, "vm12")};
  const AuditReport report =
      riscv_hv::audit_guests(guests, memory.view(), legal_config());
  CHECK(report.has(AuditCode::CrossVmidSharedWritable));
  CHECK(!report.ok());
}

void test_physical_limit_and_invalid_modes() {
  TestMemory memory;
  const GuestBuild build = build_guest(memory, 13U, 9U, legal_mappings(0x80000000U));
  AuditConfig config = legal_config();
  config.physical_limit = 0x1000U;
  const AuditReport bounded =
      riscv_hv::audit_guest(guest_spec(build, "bounded"), memory.view(), config);
  CHECK(bounded.has(AuditCode::VsRootOutOfRange));
  CHECK(bounded.has(AuditCode::GRootOutOfRange));

  GuestSpec bad_mode = guest_spec(build, "bad-mode");
  bad_mode.vsatp = make_vsatp(8U, 1U, build.vs.root_ppn());
  const AuditReport bad_vs =
      riscv_hv::audit_guest(bad_mode, memory.view(), legal_config());
  CHECK(bad_vs.has(AuditCode::InvalidVsatpMode));

  bad_mode = guest_spec(build, "bad-g-mode");
  bad_mode.hgatp = make_hgatp(8U, 13U, build.g.root_ppn());
  const AuditReport bad_g =
      riscv_hv::audit_guest(bad_mode, memory.view(), legal_config());
  CHECK(bad_g.has(AuditCode::InvalidHgatpMode));
}

}  // namespace

int main() {
  test_csr_decoding_and_range_helpers();
  test_legal_sv48_dual_stage_and_multi_vmid();
  test_legal_sv57_dual_stage();
  test_hgatp_alignment_and_reserved_bits();
  test_illegal_pte_and_large_page_alignment();
  test_pbmt_rules();
  test_pmp_large_page_overlap();
  test_joint_wx_and_privilege_alias();
  test_gstage_user_reserved_and_nonleaf_rules();
  test_cross_vmid_shared_writable_hpa();
  test_physical_limit_and_invalid_modes();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d check(s) failed\n", g_failures);
    return 1;
  }
  std::printf("all riscv_hv_audit tests passed\n");
  return 0;
}
