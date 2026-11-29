#include "riscv_hv_audit/riscv_hv_audit.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace riscv_hv {
namespace {

constexpr std::uint64_t kPteValid = std::uint64_t{1} << 0U;
constexpr std::uint64_t kPteRead = std::uint64_t{1} << 1U;
constexpr std::uint64_t kPteWrite = std::uint64_t{1} << 2U;
constexpr std::uint64_t kPteExecute = std::uint64_t{1} << 3U;
constexpr std::uint64_t kPteUser = std::uint64_t{1} << 4U;
constexpr std::uint64_t kPteGlobal = std::uint64_t{1} << 5U;
constexpr std::uint64_t kPteAccessed = std::uint64_t{1} << 6U;
constexpr std::uint64_t kPteDirty = std::uint64_t{1} << 7U;
constexpr std::uint64_t kPteN = std::uint64_t{1} << 63U;
constexpr std::uint64_t kPtePpnMask = (std::uint64_t{1} << 44U) - 1U;
constexpr std::uint64_t kPtePbmtShift = 61U;
constexpr std::uint64_t kPtePbmtMask = std::uint64_t{0x3} << kPtePbmtShift;

constexpr std::uint8_t kModeSv48 = 9U;
constexpr std::uint8_t kModeSv57 = 10U;
constexpr std::uint64_t kNormalRootEntries = 512U;
constexpr std::uint64_t kWideRootEntries = 2048U;
constexpr std::uint64_t kEntriesPerTable = 512U;

[[nodiscard]] bool range_within(std::uint64_t base, std::uint64_t size,
                                std::uint64_t limit) noexcept {
  if (base > limit) {
    return false;
  }
  return size <= limit - base;
}

[[nodiscard]] std::uint64_t sat_add(std::uint64_t lhs,
                                    std::uint64_t rhs) noexcept {
  const std::uint64_t max = ~std::uint64_t{0};
  if (rhs > max - lhs) {
    return max;
  }
  return lhs + rhs;
}

[[nodiscard]] bool half_open_overlap(std::uint64_t lhs_begin,
                                     std::uint64_t lhs_end,
                                     std::uint64_t rhs_begin,
                                     std::uint64_t rhs_end) noexcept {
  return lhs_begin < rhs_end && rhs_begin < lhs_end;
}

[[nodiscard]] bool is_io(const DecodedPte& pte) noexcept {
  return pte.pbmt == static_cast<std::uint8_t>(Pbmt::Io);
}

[[nodiscard]] bool is_reserved_pbmt(const DecodedPte& pte) noexcept {
  return pte.pbmt == static_cast<std::uint8_t>(Pbmt::Reserved);
}

[[nodiscard]] std::uint8_t top_level(std::uint8_t mode) noexcept {
  return mode == kModeSv57 ? 4U : 3U;
}

[[nodiscard]] std::uint64_t vs_address_limit(std::uint8_t mode) noexcept {
  const unsigned bits = mode == kModeSv57 ? 57U : 48U;
  return std::uint64_t{1} << bits;
}

[[nodiscard]] std::uint64_t root_entries(bool is_g_stage) noexcept {
  return is_g_stage ? kWideRootEntries : kNormalRootEntries;
}

struct LeafInfo {
  Stage stage = Stage::System;
  std::uint8_t level = 0;
  std::uint64_t base = 0;
  std::uint64_t pa_base = 0;
  std::uint64_t size = 0;
  DecodedPte pte;
};

struct HpaRange {
  std::uint64_t begin = 0;
  std::uint64_t end = 0;
};

struct WalkContext {
  bool is_g_stage = false;
  std::uint8_t mode = 0;
  std::uint8_t top = 0;
  const PhysMemory* memory = nullptr;
  const AuditConfig* config = nullptr;
  const std::string* guest = nullptr;
  AuditReport* report = nullptr;
  std::vector<LeafInfo>* leaves = nullptr;
};

void add_finding(AuditReport& report, AuditCode code, Severity severity,
                 Stage stage, const std::string& guest, std::uint8_t level,
                 std::uint64_t va, std::uint64_t gpa, std::uint64_t hpa,
                 std::uint64_t pte, std::string detail) {
  Finding finding;
  finding.code = code;
  finding.severity = severity;
  finding.stage = stage;
  finding.level = level;
  finding.va = va;
  finding.gpa = gpa;
  finding.hpa = hpa;
  finding.pte = pte;
  finding.guest = guest;
  finding.detail = std::move(detail);
  report.add(std::move(finding));
}

[[nodiscard]] bool overlaps_any(std::uint64_t begin, std::uint64_t end,
                                const std::vector<PhysRange>& ranges) noexcept {
  for (const PhysRange& range : ranges) {
    if (range.size == 0U) {
      continue;
    }
    const std::uint64_t range_end_value = range_end(range);
    if (half_open_overlap(begin, end, range.base, range_end_value)) {
      return true;
    }
  }
  return false;
}

void walk_level(WalkContext& context, std::uint8_t level,
                std::uint64_t table_pa, std::uint64_t region_base) {
  const std::uint64_t entries =
      (context.is_g_stage && level == context.top) ? root_entries(true)
                                                  : kEntriesPerTable;
  const std::uint64_t table_bytes = entries * 8U;
  const Stage stage = context.is_g_stage ? Stage::G : Stage::Vs;

  if (!range_within(table_pa, table_bytes, context.config->physical_limit)) {
    add_finding(*context.report, AuditCode::PageTableOutOfRange,
                Severity::Error, stage, *context.guest, level, 0U, 0U, 0U, 0U,
                "page table lies outside the configured physical limit");
    return;
  }

  const unsigned shift = 12U + 9U * static_cast<unsigned>(level);
  const std::uint64_t entry_size = std::uint64_t{1} << shift;

  for (std::uint64_t index = 0; index < entries; ++index) {
    const std::uint64_t pte_pa = table_pa + index * 8U;
    std::uint64_t raw = 0;
    if (!context.memory->read64(pte_pa, raw)) {
      add_finding(*context.report, AuditCode::PhysicalReadFailure,
                  Severity::Error, stage, *context.guest, level, 0U, 0U,
                  pte_pa, 0U, "physical page-table read failed");
      return;
    }

    const DecodedPte pte = decode_pte(raw);
    if (!pte.v) {
      continue;
    }

    const std::uint64_t address = region_base + index * entry_size;
    const std::uint64_t va = context.is_g_stage ? 0U : address;
    const std::uint64_t gpa = context.is_g_stage ? address : 0U;

    if (pte.has_reserved_bits()) {
      add_finding(*context.report, AuditCode::PteReservedBitsNonzero,
                  Severity::Error, stage, *context.guest, level, va, gpa, 0U,
                  raw, "PTE reserved bits [60:54] are not zero");
      continue;
    }

    if (pte.n) {
      if (context.config->reject_svnapot) {
        add_finding(*context.report, AuditCode::PteSvnapotUnsupported,
                    Severity::Error, stage, *context.guest, level, va, gpa, 0U,
                    raw, "Svnapot N bit is set but Svnapot is unsupported");
        continue;
      }
    }

    if (is_reserved_pbmt(pte)) {
      add_finding(*context.report, AuditCode::PbmtReserved, Severity::Error,
                  stage, *context.guest, level, va, gpa, 0U, raw,
                  "PBMT=0b11 is reserved by Svpbmt");
      continue;
    }

    if (!pte.r && pte.w) {
      add_finding(*context.report, AuditCode::PteWriteWithoutRead,
                  Severity::Error, stage, *context.guest, level, va, gpa, 0U,
                  raw, "R=0, W=1 is an illegal reserved permission encoding");
      continue;
    }

    if (!pte.is_leaf()) {
      if (pte.u || pte.a || pte.d || pte.pbmt != 0U) {
        add_finding(*context.report, AuditCode::NonLeafInvalid, Severity::Error,
                    stage, *context.guest, level, va, gpa, 0U, raw,
                    "non-leaf PTE must have U=A=D=0 and PBMT=0");
        continue;
      }
      if (level == 0U) {
        add_finding(*context.report, AuditCode::NonLeafInvalid, Severity::Error,
                    stage, *context.guest, level, va, gpa, 0U, raw,
                    "level-0 PTE is not a valid leaf");
        continue;
      }
      const std::uint64_t child_pa = pte.ppn << 12U;
      walk_level(context, static_cast<std::uint8_t>(level - 1U), child_pa,
                 address);
      continue;
    }

    if (level > 0U) {
      const unsigned align_bits = static_cast<unsigned>(level);
      const std::uint64_t align_mask =
          (std::uint64_t{1} << align_bits) - 1U;
      if ((pte.ppn & align_mask) != 0U) {
        add_finding(*context.report, AuditCode::LargePageMisaligned,
                    Severity::Error, stage, *context.guest, level, va, gpa, 0U,
                    raw, "large-page PPN low bits are not naturally aligned");
        continue;
      }
    }

    const std::uint64_t leaf_pa = pte.ppn << 12U;
    const std::uint64_t size = entry_size;

    if (context.is_g_stage) {
      if (context.config->require_gstage_user && !pte.u) {
        add_finding(*context.report, AuditCode::GstageLeafUserClear,
                    Severity::Error, stage, *context.guest, level, 0U, address,
                    leaf_pa, raw, "G-stage leaf must set U=1");
      }
      if (is_io(pte) && pte.x) {
        add_finding(*context.report, AuditCode::IoLeafExecutable,
                    Severity::Error, stage, *context.guest, level, 0U, address,
                    leaf_pa, raw, "PBMT=IO leaf has X=1");
      }
      if (!range_within(leaf_pa, size, context.config->physical_limit)) {
        add_finding(*context.report, AuditCode::HpaOutOfRange, Severity::Error,
                    stage, *context.guest, level, 0U, address, leaf_pa, raw,
                    "G-stage leaf exceeds the physical address limit");
      }
      const std::uint64_t leaf_end = sat_add(leaf_pa, size);
      if (is_io(pte) &&
          overlaps_any(leaf_pa, leaf_end, context.config->ram_regions)) {
        add_finding(*context.report, AuditCode::IoMappedToRam, Severity::Error,
                    stage, *context.guest, level, 0U, address, leaf_pa, raw,
                    "PBMT=IO G-stage leaf overlaps a normal RAM region");
      }
      if (overlaps_any(leaf_pa, leaf_end, context.config->pmp_protected)) {
        add_finding(*context.report, AuditCode::PmpProtectedOverlap,
                    Severity::Error, stage, *context.guest, level, 0U, address,
                    leaf_pa, raw,
                    "G-stage leaf overlaps a PMP-protected region");
      }
    } else {
      if (!range_within(leaf_pa, size, vs_address_limit(context.mode))) {
        add_finding(*context.report, AuditCode::GpaOutOfRange, Severity::Error,
                    stage, *context.guest, level, address, leaf_pa, 0U, raw,
                    "VS-stage leaf exceeds the guest-physical address limit");
      }
      if (is_io(pte) && pte.x) {
        add_finding(*context.report, AuditCode::IoLeafExecutable,
                    Severity::Error, stage, *context.guest, level, address,
                    leaf_pa, 0U, raw, "PBMT=IO leaf has X=1");
      }
    }

    LeafInfo leaf;
    leaf.stage = stage;
    leaf.level = level;
    leaf.base = address;
    leaf.pa_base = leaf_pa;
    leaf.size = size;
    leaf.pte = pte;
    context.leaves->push_back(leaf);
  }
}

[[nodiscard]] bool validate_vsatp(const Vsatp& vsatp,
                                  const AuditConfig& config,
                                  const std::string& guest,
                                  AuditReport& report) {
  if (!is_supported_vs_mode(vsatp.mode)) {
    add_finding(report, AuditCode::InvalidVsatpMode, Severity::Error,
                Stage::System, guest, 0U, 0U, 0U, 0U, vsatp.raw,
                "vsatp.MODE must be 9 (Sv48) or 10 (Sv57)");
    return false;
  }
  const std::uint64_t root_pa = vsatp.ppn << 12U;
  if (!range_within(root_pa, kPageSize, config.physical_limit)) {
    add_finding(report, AuditCode::VsRootOutOfRange, Severity::Error,
                Stage::System, guest, 0U, 0U, 0U, root_pa, vsatp.raw,
                "VS-stage root table exceeds the physical address limit");
    return false;
  }
  return true;
}

[[nodiscard]] bool validate_hgatp(const Hgatp& hgatp,
                                  const AuditConfig& config,
                                  const std::string& guest,
                                  AuditReport& report) {
  if (!is_supported_g_mode(hgatp.mode)) {
    add_finding(report, AuditCode::InvalidHgatpMode, Severity::Error,
                Stage::System, guest, 0U, 0U, 0U, 0U, hgatp.raw,
                "hgatp.MODE must be 9 (Sv48x4) or 10 (Sv57x4)");
    return false;
  }
  if (hgatp.reserved_bits_set()) {
    add_finding(report, AuditCode::HgatpReservedBitsNonzero, Severity::Error,
                Stage::System, guest, 0U, 0U, 0U, 0U, hgatp.raw,
                "hgatp reserved bits [59:58] are not zero");
    return false;
  }
  if (!hgatp.root_is_16k_aligned()) {
    add_finding(report, AuditCode::HgatpRootMisaligned, Severity::Error,
                Stage::System, guest, 0U, 0U, 0U, hgatp.ppn << 12U, hgatp.raw,
                "hgatp.PPN must be aligned to 16 KiB ((PPN & 0x3) == 0)");
    return false;
  }
  const std::uint64_t root_pa = hgatp.ppn << 12U;
  if (!range_within(root_pa, kGStageRootAlignmentBytes,
                    config.physical_limit)) {
    add_finding(report, AuditCode::GRootOutOfRange, Severity::Error,
                Stage::System, guest, 0U, 0U, 0U, root_pa, hgatp.raw,
                "G-stage 16 KiB root table exceeds the physical address limit");
    return false;
  }
  return true;
}

struct GuestAuditData {
  GuestSpec spec;
  Vsatp vsatp;
  Hgatp hgatp;
  bool usable = false;
  std::vector<HpaRange> writable;
  std::vector<HpaRange> kernel_exec;
  std::vector<HpaRange> user_write;
};

[[nodiscard]] const std::string& guest_label(const GuestSpec& spec) noexcept {
  static const std::string kUnnamed = "guest";
  return spec.label.empty() ? kUnnamed : spec.label;
}

void audit_one(const GuestSpec& guest, const PhysMemory& memory,
               const AuditConfig& config, AuditReport& report,
               GuestAuditData& data) {
  data.spec = guest;
  data.vsatp = decode_vsatp(guest.vsatp);
  data.hgatp = decode_hgatp(guest.hgatp);

  const std::string& label = guest_label(guest);
  if (memory.read == nullptr) {
    add_finding(report, AuditCode::PhysicalReadFailure, Severity::Error,
                Stage::System, label, 0U, 0U, 0U, 0U, 0U,
                "no physical-memory read callback was provided");
    return;
  }

  const bool vs_ok = validate_vsatp(data.vsatp, config, label, report);
  const bool g_ok = validate_hgatp(data.hgatp, config, label, report);
  if (!vs_ok || !g_ok) {
    return;
  }
  data.usable = true;

  std::vector<LeafInfo> vs_leaves;
  std::vector<LeafInfo> g_leaves;

  WalkContext vs_context;
  vs_context.is_g_stage = false;
  vs_context.mode = data.vsatp.mode;
  vs_context.top = top_level(data.vsatp.mode);
  vs_context.memory = &memory;
  vs_context.config = &config;
  vs_context.guest = &label;
  vs_context.report = &report;
  vs_context.leaves = &vs_leaves;
  walk_level(vs_context, vs_context.top, data.vsatp.ppn << 12U, 0U);

  WalkContext g_context;
  g_context.is_g_stage = true;
  g_context.mode = data.hgatp.mode;
  g_context.top = top_level(data.hgatp.mode);
  g_context.memory = &memory;
  g_context.config = &config;
  g_context.guest = &label;
  g_context.report = &report;
  g_context.leaves = &g_leaves;
  walk_level(g_context, g_context.top, data.hgatp.ppn << 12U, 0U);

  for (const LeafInfo& vs_leaf : vs_leaves) {
    const std::uint64_t gpa_begin = vs_leaf.pa_base;
    const std::uint64_t gpa_end = sat_add(gpa_begin, vs_leaf.size);
    const std::uint64_t va_base = vs_leaf.base;
    std::uint64_t covered = 0;

    for (const LeafInfo& g_leaf : g_leaves) {
      const std::uint64_t g_begin = g_leaf.pa_base;
      const std::uint64_t g_end = sat_add(g_begin, g_leaf.size);
      const std::uint64_t start = std::max(gpa_begin, g_begin);
      const std::uint64_t end = std::min(gpa_end, g_end);
      if (start >= end) {
        continue;
      }

      const std::uint64_t span = end - start;
      covered = sat_add(covered, span);
      const std::uint64_t hpa_begin = g_leaf.pa_base + (start - g_begin);
      const std::uint64_t hpa_end = sat_add(hpa_begin, span);
      const std::uint64_t va_begin = va_base + (start - gpa_begin);
      const std::uint64_t gpa = start;

      const bool r_eff = vs_leaf.pte.r && g_leaf.pte.r;
      const bool w_eff = vs_leaf.pte.w && g_leaf.pte.w;
      const bool x_eff = vs_leaf.pte.x && g_leaf.pte.x;

      if (!range_within(hpa_begin, span, config.physical_limit)) {
        add_finding(report, AuditCode::HpaOutOfRange, Severity::Error,
                    Stage::Joint, label, vs_leaf.level, va_begin, gpa, hpa_begin,
                    vs_leaf.pte.raw,
                    "joint VS x G mapping exceeds the physical address limit");
      }

      if (w_eff && x_eff) {
        add_finding(report, AuditCode::JointWriteExecute, Severity::Error,
                    Stage::Joint, label, vs_leaf.level, va_begin, gpa, hpa_begin,
                    vs_leaf.pte.raw,
                    "joint effective permissions include both W and X");
      }

      const bool final_io = is_io(vs_leaf.pte) || is_io(g_leaf.pte);
      if (final_io && x_eff) {
        add_finding(report, AuditCode::IoLeafExecutable, Severity::Error,
                    Stage::Joint, label, vs_leaf.level, va_begin, gpa, hpa_begin,
                    vs_leaf.pte.raw,
                    "joint mapping is PBMT=IO and effective X=1");
      }
      if (final_io &&
          overlaps_any(hpa_begin, hpa_end, config.ram_regions)) {
        add_finding(report, AuditCode::IoMappedToRam, Severity::Error,
                    Stage::Joint, label, vs_leaf.level, va_begin, gpa, hpa_begin,
                    vs_leaf.pte.raw,
                    "joint PBMT=IO mapping overlaps a normal RAM region");
      }
      if (overlaps_any(hpa_begin, hpa_end, config.pmp_protected)) {
        add_finding(report, AuditCode::PmpProtectedOverlap, Severity::Error,
                    Stage::Joint, label, vs_leaf.level, va_begin, gpa, hpa_begin,
                    vs_leaf.pte.raw,
                    "joint VS x G mapping overlaps a PMP-protected region");
      }

      if (w_eff) {
        data.writable.push_back(HpaRange{hpa_begin, hpa_end});
      }
      if (!vs_leaf.pte.u && x_eff) {
        data.kernel_exec.push_back(HpaRange{hpa_begin, hpa_end});
      }
      if (vs_leaf.pte.u && w_eff) {
        data.user_write.push_back(HpaRange{hpa_begin, hpa_end});
      }

      (void)r_eff;
    }

    if (covered < vs_leaf.size) {
      add_finding(report, AuditCode::GstageNotMapped, Severity::Warning,
                  Stage::Joint, label, vs_leaf.level, vs_leaf.base, gpa_begin,
                  0U, vs_leaf.pte.raw,
                  "VS-stage leaf is not fully covered by G-stage leaves");
    }
  }

  for (const HpaRange& kernel : data.kernel_exec) {
    for (const HpaRange& user : data.user_write) {
      if (!half_open_overlap(kernel.begin, kernel.end, user.begin, user.end)) {
        continue;
      }
      add_finding(report, AuditCode::KernelExecUserWritableAlias,
                  Severity::Error, Stage::Joint, label, 0U, 0U, 0U, kernel.begin,
                  0U,
                  "kernel-executable page aliases a user-writable HPA range");
      add_finding(report, AuditCode::UserWritableKernelExecAlias,
                  Severity::Error, Stage::Joint, label, 0U, 0U, 0U, user.begin,
                  0U,
                  "user-writable page aliases a kernel-executable HPA range");
    }
  }
}

}  // namespace

const char* to_string(Pbmt value) noexcept {
  switch (value) {
    case Pbmt::Pma:
      return "PMA";
    case Pbmt::Nc:
      return "NC";
    case Pbmt::Io:
      return "IO";
    case Pbmt::Reserved:
      return "RESERVED";
  }
  return "UNKNOWN";
}

const char* to_string(AuditCode code) noexcept {
  switch (code) {
    case AuditCode::InvalidVsatpMode:
      return "InvalidVsatpMode";
    case AuditCode::InvalidHgatpMode:
      return "InvalidHgatpMode";
    case AuditCode::HgatpReservedBitsNonzero:
      return "HgatpReservedBitsNonzero";
    case AuditCode::HgatpRootMisaligned:
      return "HgatpRootMisaligned";
    case AuditCode::VsRootOutOfRange:
      return "VsRootOutOfRange";
    case AuditCode::GRootOutOfRange:
      return "GRootOutOfRange";
    case AuditCode::PteReservedBitsNonzero:
      return "PteReservedBitsNonzero";
    case AuditCode::PteSvnapotUnsupported:
      return "PteSvnapotUnsupported";
    case AuditCode::PteWriteWithoutRead:
      return "PteWriteWithoutRead";
    case AuditCode::NonLeafInvalid:
      return "NonLeafInvalid";
    case AuditCode::LargePageMisaligned:
      return "LargePageMisaligned";
    case AuditCode::PbmtReserved:
      return "PbmtReserved";
    case AuditCode::IoLeafExecutable:
      return "IoLeafExecutable";
    case AuditCode::GstageLeafUserClear:
      return "GstageLeafUserClear";
    case AuditCode::PhysicalReadFailure:
      return "PhysicalReadFailure";
    case AuditCode::PageTableOutOfRange:
      return "PageTableOutOfRange";
    case AuditCode::GpaOutOfRange:
      return "GpaOutOfRange";
    case AuditCode::HpaOutOfRange:
      return "HpaOutOfRange";
    case AuditCode::GstageNotMapped:
      return "GstageNotMapped";
    case AuditCode::JointWriteExecute:
      return "JointWriteExecute";
    case AuditCode::KernelExecUserWritableAlias:
      return "KernelExecUserWritableAlias";
    case AuditCode::UserWritableKernelExecAlias:
      return "UserWritableKernelExecAlias";
    case AuditCode::PmpProtectedOverlap:
      return "PmpProtectedOverlap";
    case AuditCode::IoMappedToRam:
      return "IoMappedToRam";
    case AuditCode::CrossVmidSharedWritable:
      return "CrossVmidSharedWritable";
    case AuditCode::DuplicateActiveVmid:
      return "DuplicateActiveVmid";
  }
  return "UnknownAuditCode";
}

DecodedPte decode_pte(std::uint64_t raw) noexcept {
  DecodedPte pte;
  pte.raw = raw;
  pte.ppn = (raw >> 10U) & kPtePpnMask;
  pte.pbmt = static_cast<std::uint8_t>((raw & kPtePbmtMask) >>
                                       kPtePbmtShift);
  pte.v = (raw & kPteValid) != 0U;
  pte.r = (raw & kPteRead) != 0U;
  pte.w = (raw & kPteWrite) != 0U;
  pte.x = (raw & kPteExecute) != 0U;
  pte.u = (raw & kPteUser) != 0U;
  pte.g = (raw & kPteGlobal) != 0U;
  pte.a = (raw & kPteAccessed) != 0U;
  pte.d = (raw & kPteDirty) != 0U;
  pte.n = (raw & kPteN) != 0U;
  return pte;
}

Vsatp decode_vsatp(std::uint64_t raw) noexcept {
  Vsatp vsatp;
  vsatp.raw = raw;
  vsatp.mode = static_cast<std::uint8_t>((raw >> 60U) & 0xFU);
  vsatp.asid = static_cast<std::uint16_t>((raw >> 44U) & 0xFFFFU);
  vsatp.ppn = raw & kPtePpnMask;
  return vsatp;
}

Hgatp decode_hgatp(std::uint64_t raw) noexcept {
  Hgatp hgatp;
  hgatp.raw = raw;
  hgatp.mode = static_cast<std::uint8_t>((raw >> 60U) & 0xFU);
  hgatp.vmid = static_cast<std::uint16_t>((raw >> 44U) & 0x3FFFU);
  hgatp.ppn = raw & kPtePpnMask;
  return hgatp;
}

bool is_supported_vs_mode(std::uint8_t mode) noexcept {
  return mode == kModeSv48 || mode == kModeSv57;
}

bool is_supported_g_mode(std::uint8_t mode) noexcept {
  return mode == kModeSv48 || mode == kModeSv57;
}

std::uint64_t range_end(PhysRange range) noexcept {
  return sat_add(range.base, range.size);
}

bool ranges_overlap(PhysRange lhs, PhysRange rhs) noexcept {
  if (lhs.size == 0U || rhs.size == 0U) {
    return false;
  }
  return half_open_overlap(lhs.base, range_end(lhs), rhs.base, range_end(rhs));
}

bool AuditReport::ok() const noexcept {
  return error_count() == 0U;
}

bool AuditReport::has(AuditCode code) const noexcept {
  return first(code) != nullptr;
}

std::size_t AuditReport::count(AuditCode code) const noexcept {
  std::size_t total = 0;
  for (const Finding& finding : findings) {
    if (finding.code == code) {
      ++total;
    }
  }
  return total;
}

std::size_t AuditReport::error_count() const noexcept {
  std::size_t total = 0;
  for (const Finding& finding : findings) {
    if (finding.severity == Severity::Error) {
      ++total;
    }
  }
  return total;
}

std::size_t AuditReport::warning_count() const noexcept {
  std::size_t total = 0;
  for (const Finding& finding : findings) {
    if (finding.severity == Severity::Warning) {
      ++total;
    }
  }
  return total;
}

const Finding* AuditReport::first(AuditCode code) const noexcept {
  for (const Finding& finding : findings) {
    if (finding.code == code) {
      return &finding;
    }
  }
  return nullptr;
}

void AuditReport::add(Finding finding) {
  findings.push_back(std::move(finding));
}

AuditReport audit_guest(const GuestSpec& guest, const PhysMemory& memory,
                        const AuditConfig& config) {
  AuditReport report;
  GuestAuditData data;
  audit_one(guest, memory, config, report, data);
  return report;
}

AuditReport audit_guests(const std::vector<GuestSpec>& guests,
                         const PhysMemory& memory,
                         const AuditConfig& config) {
  AuditReport report;
  std::vector<GuestAuditData> data;
  data.reserve(guests.size());

  for (const GuestSpec& guest : guests) {
    GuestAuditData guest_data;
    audit_one(guest, memory, config, report, guest_data);
    data.push_back(std::move(guest_data));
  }

  for (std::size_t i = 0; i < data.size(); ++i) {
    for (std::size_t j = i + 1U; j < data.size(); ++j) {
      if (!data[i].usable || !data[j].usable) {
        continue;
      }
      if (data[i].hgatp.vmid == data[j].hgatp.vmid) {
        add_finding(report, AuditCode::DuplicateActiveVmid, Severity::Warning,
                    Stage::Joint, guest_label(data[i].spec), 0U, 0U, 0U, 0U, 0U,
                    "multiple audited guests use the same active VMID");
        continue;
      }

      bool reported = false;
      for (const HpaRange& lhs : data[i].writable) {
        for (const HpaRange& rhs : data[j].writable) {
          if (!half_open_overlap(lhs.begin, lhs.end, rhs.begin, rhs.end)) {
            continue;
          }
          if (!reported) {
            const std::string detail =
                "writable HPA range is shared between VMID " +
                std::to_string(data[i].hgatp.vmid) + " (" +
                guest_label(data[i].spec) + ") and VMID " +
                std::to_string(data[j].hgatp.vmid) + " (" +
                guest_label(data[j].spec) + ")";
            add_finding(report, AuditCode::CrossVmidSharedWritable,
                        Severity::Error, Stage::Joint,
                        guest_label(data[i].spec) + " <-> " +
                            guest_label(data[j].spec),
                        0U, 0U, 0U, std::max(lhs.begin, rhs.begin), 0U, detail);
            reported = true;
          }
        }
      }
    }
  }

  return report;
}

}  // namespace riscv_hv
