#include "ept_verifier/ept_verifier.hpp"

#include <algorithm>
#include <sstream>
#include <utility>

namespace eptv {

namespace {

using u8 = std::uint8_t;
using u64 = std::uint64_t;

u64 load_le64(const u8* p) {
  u64 value = 0;
  for (unsigned byte = 0; byte < 8U; ++byte) {
    value |= static_cast<u64>(p[byte]) << (8U * byte);
  }
  return value;
}

std::string hex_u64(u64 value) {
  std::ostringstream out;
  out << "0x" << std::hex << value;
  return out.str();
}

unsigned normalize_pa_bits(unsigned bits) {
  if (bits < 12U) {
    return 12U;
  }
  if (bits > 52U) {
    return 52U;
  }
  return bits;
}

// Mask of the physical-address field: entry bits [pa_bits-1 : 12].
u64 address_field_mask(unsigned phys_addr_bits) {
  const unsigned pa = normalize_pa_bits(phys_addr_bits);
  const u64 all_bits = (pa >= 64U) ? ~0ULL : ((1ULL << pa) - 1ULL);
  return all_bits & ~(kPageSize4K - 1ULL);
}

// Bits that must read zero in a baseline (52-bit PA, pre-new-feature) EPT
// entry: bit 11 (reserved) and upper address bits [pa : 62], except SPP at
// bit 61 which is an architecturally defined flag. Bit 63 is SVE.
u64 reserved_bit_mask(unsigned phys_addr_bits) {
  const unsigned pa = normalize_pa_bits(phys_addr_bits);
  u64 mask = (1ULL << 11);
  if (pa <= 62U) {
    u64 upper = (~0ULL << pa) & ((1ULL << 63) - 1ULL);
    upper &= ~kBitSpp;
    mask |= upper;
  }
  return mask;
}

bool is_large_leaf(Level level, const EntryView& view) {
  return (level == Level::Pd && view.ps) ||
         (level == Level::Pdpt && view.ps);
}

Issue make_issue(IssueCode code, Severity severity, std::string message,
                 std::uint32_t tenant_id, Level level, std::size_t index,
                 u64 raw_entry, u64 gpa, u64 hpa) {
  Issue issue;
  issue.code = code;
  issue.severity = severity;
  issue.code_name = issue_code_name(code);
  issue.message = std::move(message);
  issue.tenant_id = tenant_id;
  issue.level = level;
  issue.entry_index = index;
  issue.raw_entry = raw_entry;
  issue.gpa = gpa;
  issue.hpa = hpa;
  return issue;
}

void append_issue(AuditReport& report, IssueCode code, Severity severity,
                  std::string message, std::uint32_t tenant_id, Level level,
                  std::size_t index, u64 raw_entry, u64 gpa, u64 hpa) {
  report.issues.push_back(make_issue(code, severity, std::move(message),
                                     tenant_id, level, index, raw_entry, gpa,
                                     hpa));
}

std::string rights_string(const Mapping& mapping) {
  std::string text;
  text += mapping.r ? 'R' : '-';
  text += mapping.w ? 'W' : '-';
  text += mapping.x ? 'X' : '-';
  if (mapping.xu) {
    text += "+XU";
  }
  return text;
}

// Validates the encoding of a single entry and appends structural issues.
// Returns false when the entry must not be expanded/descended into.
bool validate_entry_encoding(const EntryView& view, Level level,
                             std::size_t index, u64 entry_gpa,
                             const PolicyConfig& config, AuditReport& report,
                             std::uint32_t tenant_id) {
  const u64 raw = view.raw;
  const bool large_leaf = is_large_leaf(level, view);
  const bool is_4k_leaf = (level == Level::Pt);
  const bool is_leaf = is_4k_leaf || large_leaf;
  bool reject = false;

  if (config.check_illegal_r0w1 && !view.r && view.w) {
    append_issue(report, IssueCode::IllegalR0W1, Severity::Error,
                 std::string("EPT entry at ") + level_name(level) + "[" +
                     std::to_string(index) +
                     "] has R=0 but W=1, an illegal permission combination",
                 tenant_id, level, index, raw, entry_gpa,
                 view.address_field);
    reject = true;
  }

  if ((level == Level::Pml4 || level == Level::Pml5) && view.ps) {
    append_issue(report, IssueCode::PsInvalidAtLevel, Severity::Error,
                 "PS=1 is only valid in PDPT (1 GiB) and PD (2 MiB) entries; "
                 "the " +
                     std::string(level_name(level)) + " entry at index " +
                     std::to_string(index) + " cannot be a large page",
                 tenant_id, level, index, raw, entry_gpa,
                 view.address_field);
    reject = true;
  }

  if (config.check_reserved_bits) {
    u64 bad_bits = raw & reserved_bit_mask(config.phys_addr_bits);
    if (!is_leaf && view.ipat) {
      bad_bits |= kBitIpAt;  // IPAT (bit 6) is defined for leaf entries only
    }
    if (bad_bits != 0) {
      append_issue(report, IssueCode::ReservedBitsSet, Severity::Error,
                   std::string("EPT entry at ") + level_name(level) + "[" +
                       std::to_string(index) +
                       "] sets reserved / non-applicable hardware bits: " +
                       hex_u64(bad_bits) + " (raw=" + hex_u64(raw) + ")",
                   tenant_id, level, index, raw, entry_gpa,
                   view.address_field);
      reject = true;
    }
  }

  if (config.check_memory_types) {
    if (!is_leaf) {
      if (view.memory_type != 0U) {
        append_issue(report, IssueCode::NonLeafMemoryTypeSet, Severity::Error,
                     "Non-leaf " + std::string(level_name(level)) + " entry[" +
                         std::to_string(index) +
                         "] carries EPT memory type " +
                         std::to_string(view.memory_type) + " (" +
                         memory_type_name(view.memory_type) +
                         "); the MT field (bits 5:3) is reserved in table "
                         "pointer entries and must be zero",
                     tenant_id, level, index, raw, entry_gpa,
                     view.address_field);
        reject = true;
      }
    } else if (!is_legal_memory_type(view.memory_type)) {
      append_issue(report, IssueCode::InvalidLeafMemoryType, Severity::Error,
                   std::string("Leaf entry at ") + level_name(level) + "[" +
                       std::to_string(index) +
                       "] uses reserved EPT memory type encoding " +
                       std::to_string(view.memory_type) +
                       " (valid: 0=UC, 1=WC, 6=WB)",
                   tenant_id, level, index, raw, entry_gpa,
                   view.address_field);
      reject = true;
    }
  }

  if (view.spp && !is_4k_leaf) {
    append_issue(report, IssueCode::SppOnUnsupportedEntry, Severity::Error,
                 "SPP (bit 61) is only defined for a 4 KiB PT leaf entry; "
                 "entry at " +
                     std::string(level_name(level)) + "[" +
                     std::to_string(index) + "] cannot carry SPP",
                 tenant_id, level, index, raw, entry_gpa,
                 view.address_field);
    reject = true;
  }

  if (config.check_alignment && large_leaf) {
    const u64 page_size =
        (level == Level::Pd) ? kPageSize2M : kPageSize1G;
    const u64 unaligned =
        raw & address_field_mask(config.phys_addr_bits) & (page_size - 1ULL);
    if (unaligned != 0) {
      append_issue(report, IssueCode::LargePageMisaligned, Severity::Error,
                   std::string(level_name(level)) + " PS=1 " +
                       (page_size == kPageSize2M ? "2 MiB" : "1 GiB") +
                       " large-page base is not naturally aligned to " +
                       hex_u64(page_size) +
                       "; nonzero low address bits: " + hex_u64(unaligned) +
                       " (raw=" + hex_u64(raw) + ")",
                   tenant_id, level, index, raw, entry_gpa,
                   view.address_field);
      reject = true;
    }
  }

  return !reject;
}

// Expands one tenant EPT tree and collects leaf mappings.
class TreeWalker {
 public:
  TreeWalker(const TenantEpt& tenant, const PolicyConfig& config,
             AuditReport& report)
      : tenant_(tenant),
        config_(config),
        report_(report),
        pa_bits_(normalize_pa_bits(config.phys_addr_bits)) {}

  void run() {
    if (tenant_.pages == nullptr) {
      append_issue(report_, IssueCode::NullPageSource, Severity::Error,
                   "Tenant " + std::to_string(tenant_.tenant_id) +
                       " EPT has no PageSource; cannot parse root page at HPA " +
                       hex_u64(tenant_.root_hpa),
                   tenant_.tenant_id, tenant_.root_level, 0, 0, 0,
                   tenant_.root_hpa);
      return;
    }
    walk(tenant_.root_hpa, tenant_.root_level, 0);
  }

 private:
  const TenantEpt& tenant_;
  const PolicyConfig& config_;
  AuditReport& report_;
  unsigned pa_bits_;

  void walk(u64 hpa, Level level, u64 gpa_base) {
    const std::array<u8, kTablePageBytes>* page = tenant_.pages->page_at(hpa);
    if (page == nullptr) {
      append_issue(report_, IssueCode::PageUnavailable, Severity::Error,
                   std::string("EPT ") + level_name(level) + " table page at HPA " +
                       hex_u64(hpa) + " is not supplied by the PageSource",
                   tenant_.tenant_id, level, 0, 0, gpa_base, hpa);
      return;
    }
    ++report_.pages_walked;

    for (std::size_t index = 0; index < kEntriesPerPage; ++index) {
      const u8* entry_bytes = page->data() + index * 8U;
      const u64 raw = load_le64(entry_bytes);
      const EntryView view = decode_entry(raw, level, pa_bits_);
      const u64 entry_gpa =
          gpa_base + static_cast<u64>(index) * entry_span_bytes(level);

      if (!view.present) {
        continue;
      }
      if (!validate_entry_encoding(view, level, index, entry_gpa, config_,
                                   report_, tenant_.tenant_id)) {
        continue;
      }

      if (level == Level::Pt) {
        emit_leaf(view, Level::Pt, kPageSize4K, index, entry_gpa);
      } else if (level == Level::Pd && view.ps) {
        emit_leaf(view, Level::Pd, kPageSize2M, index, entry_gpa);
      } else if (level == Level::Pdpt && view.ps) {
        emit_leaf(view, Level::Pdpt, kPageSize1G, index, entry_gpa);
      } else {
        const Level child_level =
            static_cast<Level>(static_cast<unsigned>(level) - 1U);
        walk(view.address_field, child_level, entry_gpa);
      }
    }
  }

  void emit_leaf(const EntryView& view, Level level, u64 size,
                 std::size_t index, u64 gpa) {
    const u64 hpa_base = view.address_field & ~(size - 1ULL);

    Mapping mapping;
    mapping.tenant_id = tenant_.tenant_id;
    mapping.leaf_level = level;
    mapping.gpa_base = gpa;
    mapping.hpa_base = hpa_base;
    mapping.size = size;
    mapping.r = view.r;
    mapping.w = view.w;
    mapping.x = view.x;
    mapping.xu = view.xu;
    mapping.ipat = view.ipat;
    mapping.accessed = view.accessed;
    mapping.dirty = view.dirty;
    mapping.spp = view.spp;
    mapping.sve = view.sve;
    mapping.memory_type = view.memory_type;
    mapping.raw_entry = view.raw;

    if (config_.check_protected_ranges) {
      for (const MemoryRange& range : config_.protected_ranges) {
        if (!range.overlaps(hpa_base, size)) {
          continue;
        }
        append_issue(report_, IssueCode::ProtectedRangeMapped, Severity::Error,
                     "Tenant " + std::to_string(tenant_.tenant_id) +
                         " maps GPA " + hex_u64(gpa) + " (" +
                         hex_u64(size) + " bytes, " + rights_string(mapping) +
                         ") to HPA " + hex_u64(hpa_base) +
                         ", which overlaps protected host range '" + range.name +
                         "' [" + hex_u64(range.base) + ", " +
                         hex_u64(range.base + range.size) + ")",
                     tenant_.tenant_id, level, index, view.raw, gpa, hpa_base);
      }
    }

    if (config_.check_kernel_wx && mapping.w && mapping.x) {
      append_issue(report_, IssueCode::KernelWritableExecutable,
                   Severity::Error,
                   "Kernel/supervisor page GPA " + hex_u64(gpa) + " -> HPA " +
                       hex_u64(hpa_base) + " has W=1 and X=1, violating the "
                       "kernel W^X policy",
                   tenant_.tenant_id, level, index, view.raw, gpa, hpa_base);
    }

    if (config_.check_user_xu && mapping.w && mapping.xu) {
      append_issue(report_, IssueCode::UserWritableUserExecutable,
                   Severity::Error,
                   "User page GPA " + hex_u64(gpa) + " -> HPA " +
                       hex_u64(hpa_base) + " is writable (W=1) and has XU=1, "
                       "violating the user W^X / MBEC policy",
                   tenant_.tenant_id, level, index, view.raw, gpa, hpa_base);
    }

    if (!config_.mbec_enabled && mapping.xu) {
      append_issue(report_, IssueCode::XuWithoutMbec, Severity::Warning,
                   "Entry GPA " + hex_u64(gpa) + " sets XU=1 but the MBEC "
                   "VM-execution control is disabled; the XU bit is ignored "
                   "by hardware in this configuration",
                   tenant_.tenant_id, level, index, view.raw, gpa, hpa_base);
    }

    if (mapping.spp && level == Level::Pt && config_.check_spp_w0) {
      if (mapping.w) {
        append_issue(report_, IssueCode::SppMaskOnWritablePage,
                     Severity::Error,
                     "SPP-enabled 4 KiB page GPA " + hex_u64(gpa) + " -> HPA " +
                         hex_u64(hpa_base) + " has W=1; the 128-byte SPP "
                         "sub-page permission mask is only authoritative on "
                         "pages with W=0",
                     tenant_.tenant_id, level, index, view.raw, gpa, hpa_base);
      } else {
        SppMask mask;
        const bool have_mask =
            (tenant_.spp != nullptr) &&
            tenant_.spp->get(tenant_.tenant_id, gpa, mask);
        if (!have_mask && config_.warn_missing_spp_mask) {
          append_issue(report_, IssueCode::SppMaskMissing, Severity::Warning,
                       "SPP=1 4 KiB page GPA " + hex_u64(gpa) + " -> HPA " +
                           hex_u64(hpa_base) +
                           " has W=0 but no 128-byte SPP mask was supplied "
                           "by the SppMaskProvider",
                       tenant_.tenant_id, level, index, view.raw, gpa,
                       hpa_base);
        }
      }
    }

    report_.mappings.push_back(std::move(mapping));
  }
};

// Sweep all expanded mappings and detect HPA aliases with conflicting rights.
void audit_aliases(AuditReport& report, const PolicyConfig& config) {
  if (!config.check_alias_conflicts || report.mappings.size() < 2U) {
    return;
  }

  std::vector<std::size_t> order(report.mappings.size());
  for (std::size_t i = 0; i < order.size(); ++i) {
    order[i] = i;
  }
  std::sort(order.begin(), order.end(), [&](std::size_t lhs, std::size_t rhs) {
    const Mapping& left = report.mappings[lhs];
    const Mapping& right = report.mappings[rhs];
    if (left.hpa_base != right.hpa_base) {
      return left.hpa_base < right.hpa_base;
    }
    return left.size < right.size;
  });

  for (std::size_t ii = 0; ii < order.size(); ++ii) {
    const Mapping& first = report.mappings[order[ii]];
    for (std::size_t jj = ii + 1; jj < order.size(); ++jj) {
      const Mapping& second = report.mappings[order[jj]];
      if (second.hpa_base >= first.hpa_base + first.size) {
        break;
      }
      // The HPA intervals overlap on at least one 4 KiB host frame.
      if (first.tenant_id == second.tenant_id &&
          first.gpa_base == second.gpa_base && first.size == second.size) {
        continue;  // same placement (duplicate record), not an alias
      }

      const u64 overlap_base = std::max(first.hpa_base, second.hpa_base);
      const u64 overlap_end =
          std::min(first.hpa_base + first.size, second.hpa_base + second.size);
      const bool first_exec = first.x || first.xu;
      const bool second_exec = second.x || second.xu;
      const bool wx_bypass =
          (first.w && second_exec) || (second.w && first_exec);
      const bool identical_rights =
          first.r == second.r && first.w == second.w &&
          first.x == second.x && first.xu == second.xu;

      const std::string first_loc =
          "tenant=" + std::to_string(first.tenant_id) + " GPA " +
          hex_u64(first.gpa_base) + " HPA " + hex_u64(first.hpa_base) + " (" +
          hex_u64(first.size) + ", " + rights_string(first) + ")";
      const std::string second_loc =
          "tenant=" + std::to_string(second.tenant_id) + " GPA " +
          hex_u64(second.gpa_base) + " HPA " + hex_u64(second.hpa_base) +
          " (" + hex_u64(second.size) + ", " + rights_string(second) + ")";

      if (wx_bypass) {
        append_issue(report, IssueCode::HpaAliasWxConflict, Severity::Error,
                     "Same host physical frame(s) around HPA " +
                         hex_u64(overlap_base) + " are aliased at two distinct "
                         "GPAs with W^X-conflicting rights: [" + first_loc +
                         "] vs [" + second_loc +
                         "]; a writable alias and an executable alias together "
                         "bypass W^X",
                     first.tenant_id, first.leaf_level, 0, first.raw_entry,
                     first.gpa_base, overlap_base);
      } else if (!identical_rights) {
        const Severity severity =
            config.reject_any_alias_rights_mismatch ? Severity::Error
                                                    : Severity::Warning;
        append_issue(report, IssueCode::HpaAliasRightsMismatch, severity,
                     "Same host physical frame(s) around HPA " +
                         hex_u64(overlap_base) + " are aliased at two distinct "
                         "GPAs with differing permission sets: [" + first_loc +
                         "] vs [" + second_loc + "]",
                     first.tenant_id, first.leaf_level, 0, first.raw_entry,
                     first.gpa_base, overlap_base);
      }
      (void)overlap_end;
    }
  }
}

}  // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

bool is_legal_memory_type(unsigned raw_value) {
  return raw_value == 0U || raw_value == 1U || raw_value == 6U;
}

const char* memory_type_name(unsigned raw_value) {
  switch (raw_value) {
    case 0U:
      return "UC";
    case 1U:
      return "WC";
    case 6U:
      return "WB";
    default:
      return "reserved";
  }
}

const char* level_name(Level level) {
  switch (level) {
    case Level::Pml5:
      return "PML5";
    case Level::Pml4:
      return "PML4";
    case Level::Pdpt:
      return "PDPT";
    case Level::Pd:
      return "PD";
    case Level::Pt:
      return "PT";
  }
  return "UNKNOWN";
}

u64 entry_span_bytes(Level level) {
  const unsigned shift = 12U + 9U * (static_cast<unsigned>(level) - 1U);
  return 1ULL << shift;
}

const char* issue_code_name(IssueCode code) {
  switch (code) {
    case IssueCode::None:
      return "NONE";
    case IssueCode::IllegalR0W1:
      return "ILLEGAL_R0_W1";
    case IssueCode::ReservedBitsSet:
      return "RESERVED_BITS_SET";
    case IssueCode::NonLeafMemoryTypeSet:
      return "NONLEAF_MEMORY_TYPE_SET";
    case IssueCode::InvalidLeafMemoryType:
      return "INVALID_LEAF_MEMORY_TYPE";
    case IssueCode::PsInvalidAtLevel:
      return "PS_INVALID_AT_LEVEL";
    case IssueCode::LargePageMisaligned:
      return "LARGE_PAGE_MISALIGNED";
    case IssueCode::AddressOutOfRange:
      return "ADDRESS_OUT_OF_RANGE";
    case IssueCode::TruncatedPage:
      return "TRUNCATED_PAGE";
    case IssueCode::PageUnavailable:
      return "PAGE_UNAVAILABLE";
    case IssueCode::NullPageSource:
      return "NULL_PAGE_SOURCE";
    case IssueCode::ProtectedRangeMapped:
      return "PROTECTED_RANGE_MAPPED";
    case IssueCode::HpaAliasWxConflict:
      return "HPA_ALIAS_WX_CONFLICT";
    case IssueCode::HpaAliasRightsMismatch:
      return "HPA_ALIAS_RIGHTS_MISMATCH";
    case IssueCode::KernelWritableExecutable:
      return "KERNEL_WRITABLE_EXECUTABLE";
    case IssueCode::UserWritableUserExecutable:
      return "USER_WRITABLE_USER_EXECUTABLE";
    case IssueCode::XuWithoutMbec:
      return "XU_WITHOUT_MBEC";
    case IssueCode::SppOnUnsupportedEntry:
      return "SPP_ON_UNSUPPORTED_ENTRY";
    case IssueCode::SppMaskOnWritablePage:
      return "SPP_MASK_ON_WRITABLE_PAGE";
    case IssueCode::SppMaskMissing:
      return "SPP_MASK_MISSING";
  }
  return "UNKNOWN_ISSUE";
}

bool MemoryRange::contains(u64 address) const {
  return address >= base && address < base + size;
}

bool MemoryRange::overlaps(u64 range_base, u64 range_size) const {
  return range_base < base + size && base < range_base + range_size;
}

std::vector<MemoryRange> default_protected_ranges() {
  return {
      MemoryRange{kLocalApicBase, kPageSize4K, "Local APIC MMIO register page"},
      MemoryRange{kIoApicBase, kPageSize4K, "I/O APIC MMIO register page"},
      MemoryRange{kIntelVtdIommuBase, kPageSize4K,
                  "Intel VT-d (IOMMU) MMIO register page"},
  };
}

bool SppMask::allows_write(std::size_t slot) const {
  return slot < kSppMaskBytes && bytes[slot] != 0U;
}

std::size_t SppMask::writable_slot_count() const {
  std::size_t count = 0;
  for (u8 value : bytes) {
    if (value != 0U) {
      ++count;
    }
  }
  return count;
}

bool InMemorySppProvider::Key::operator<(const Key& other) const {
  if (tenant_id != other.tenant_id) {
    return tenant_id < other.tenant_id;
  }
  return gpa_base < other.gpa_base;
}

void InMemorySppProvider::set(std::uint32_t tenant_id, u64 gpa_4k_base,
                             const SppMask& mask) {
  masks_[Key{tenant_id, gpa_4k_base}] = mask;
}

bool InMemorySppProvider::get(std::uint32_t tenant_id, u64 gpa_4k_base,
                              SppMask& out) const {
  const auto it = masks_.find(Key{tenant_id, gpa_4k_base});
  if (it == masks_.end()) {
    return false;
  }
  out = it->second;
  return true;
}

SppMaskProvider::~SppMaskProvider() = default;
PageSource::~PageSource() = default;

bool MemoryPageSource::add_page(u64 hpa, const u8* data, std::size_t length) {
  if (data == nullptr || length != kTablePageBytes) {
    return false;
  }
  std::array<u8, kTablePageBytes> page{};
  for (std::size_t i = 0; i < kTablePageBytes; ++i) {
    page[i] = data[i];
  }
  pages_[hpa] = page;
  return true;
}

bool MemoryPageSource::add_page(
    u64 hpa, const std::array<u8, kTablePageBytes>& page) {
  pages_[hpa] = page;
  return true;
}

const std::array<u8, kTablePageBytes>* MemoryPageSource::page_at(
    u64 hpa) const {
  const auto it = pages_.find(hpa);
  if (it == pages_.end()) {
    return nullptr;
  }
  return &it->second;
}

bool MemoryPageSource::has_page(u64 hpa) const {
  return pages_.find(hpa) != pages_.end();
}

std::size_t MemoryPageSource::page_count() const {
  return pages_.size();
}

EntryView decode_entry(u64 raw, Level level, unsigned phys_addr_bits) {
  (void)level;  // level changes interpretation (PS semantics), not decoding
  EntryView view;
  view.raw = raw;
  view.r = (raw & kBitR) != 0;
  view.w = (raw & kBitW) != 0;
  view.x = (raw & kBitX) != 0;
  view.xu = (raw & kBitXu) != 0;
  view.ipat = (raw & kBitIpAt) != 0;
  view.ps = (raw & kBitPs) != 0;
  view.accessed = (raw & kBitA) != 0;
  view.dirty = (raw & kBitD) != 0;
  view.spp = (raw & kBitSpp) != 0;
  view.sve = (raw & kBitSve) != 0;
  view.memory_type = static_cast<unsigned>((raw >> 3) & 0x7ULL);
  view.address_field = raw & address_field_mask(phys_addr_bits);
  view.present = view.r || view.w || view.x;
  return view;
}

PageParseResult parse_ept_page(const u8* bytes, std::size_t length,
                              Level level, u64 page_hpa,
                              unsigned phys_addr_bits) {
  PageParseResult result;
  result.level = level;
  result.page_hpa = page_hpa;

  if (bytes == nullptr || length != kTablePageBytes) {
    result.length_valid = false;
    result.issues.push_back(make_issue(
        IssueCode::TruncatedPage, Severity::Error,
        "Raw EPT page must be exactly " + std::to_string(kTablePageBytes) +
            " bytes (received " + std::to_string(length) + ")",
        0, level, 0, 0, 0, page_hpa));
    return result;
  }

  result.length_valid = true;
  PolicyConfig config;
  config.phys_addr_bits = phys_addr_bits;
  AuditReport structural;

  for (std::size_t index = 0; index < kEntriesPerPage; ++index) {
    const u64 raw = load_le64(bytes + index * 8U);
    result.entries[index] = decode_entry(raw, level, phys_addr_bits);
    const u64 entry_gpa =
        static_cast<u64>(index) * entry_span_bytes(level);
    validate_entry_encoding(result.entries[index], level, index, entry_gpa,
                           config, structural, 0);
  }

  result.issues = std::move(structural.issues);
  return result;
}

bool AuditReport::ok() const {
  for (const Issue& issue : issues) {
    if (issue.severity == Severity::Error) {
      return false;
    }
  }
  return true;
}

std::size_t AuditReport::count_code(IssueCode code) const {
  std::size_t count = 0;
  for (const Issue& issue : issues) {
    if (issue.code == code) {
      ++count;
    }
  }
  return count;
}

const Issue* AuditReport::first_issue(IssueCode code) const {
  for (const Issue& issue : issues) {
    if (issue.code == code) {
      return &issue;
    }
  }
  return nullptr;
}

bool AuditReport::has_code(IssueCode code) const {
  return first_issue(code) != nullptr;
}

std::vector<const Issue*> AuditReport::all_with_code(IssueCode code) const {
  std::vector<const Issue*> matches;
  for (const Issue& issue : issues) {
    if (issue.code == code) {
      matches.push_back(&issue);
    }
  }
  return matches;
}

bool PageParseResult::has_code(IssueCode code) const {
  return first_issue(code) != nullptr;
}

std::size_t PageParseResult::count_code(IssueCode code) const {
  std::size_t count = 0;
  for (const Issue& issue : issues) {
    if (issue.code == code) {
      ++count;
    }
  }
  return count;
}

const Issue* PageParseResult::first_issue(IssueCode code) const {
  for (const Issue& issue : issues) {
    if (issue.code == code) {
      return &issue;
    }
  }
  return nullptr;
}

AuditReport audit_tenant(const TenantEpt& tenant,
                        const PolicyConfig& config) {
  const std::vector<TenantEpt> tenants{tenant};
  return audit_all(tenants, config);
}

AuditReport audit_all(const std::vector<TenantEpt>& tenants,
                       const PolicyConfig& config) {
  AuditReport report;
  for (const TenantEpt& tenant : tenants) {
    TreeWalker walker(tenant, config, report);
    walker.run();
  }
  audit_aliases(report, config);
  return report;
}

}  // namespace eptv
