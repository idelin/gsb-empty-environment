#include "arm64/stage2_verifier.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <utility>

namespace arm64::stage2 {
namespace {

constexpr std::uint64_t kMaxU64 = std::numeric_limits<std::uint64_t>::max();
constexpr std::uint64_t kFourKiB = 4096ULL;
constexpr std::uint64_t kSixteenKiB = 16384ULL;
constexpr std::uint64_t kSixtyFourKiB = 65536ULL;
constexpr std::uint64_t kContiguousBit = 1ULL << 52U;
constexpr std::uint64_t kAfBit = 1ULL << 10U;

constexpr std::uint64_t bit(unsigned index) noexcept {
  return std::uint64_t{1} << index;
}

bool add_overflows(std::uint64_t lhs, std::uint64_t rhs) noexcept {
  return lhs > kMaxU64 - rhs;
}

std::uint64_t granule_bytes(Granule granule) noexcept {
  switch (granule) {
    case Granule::k4KiB:
      return kFourKiB;
    case Granule::k16KiB:
      return kSixteenKiB;
    case Granule::k64KiB:
      return kSixtyFourKiB;
  }
  return kFourKiB;
}

std::uint8_t granule_shift(Granule granule) noexcept {
  switch (granule) {
    case Granule::k4KiB:
      return 12U;
    case Granule::k16KiB:
      return 14U;
    case Granule::k64KiB:
      return 16U;
  }
  return 12U;
}

std::uint8_t index_stride(Granule granule) noexcept {
  switch (granule) {
    case Granule::k4KiB:
      return 9U;
    case Granule::k16KiB:
      return 11U;
    case Granule::k64KiB:
      return 13U;
  }
  return 9U;
}

std::uint64_t input_address_limit(std::uint8_t input_bits) noexcept {
  if (input_bits >= 64U) {
    return kMaxU64;
  }
  return bit(input_bits);
}

std::uint64_t entry_size(std::uint8_t level, const Vtcr& vtcr) noexcept {
  const unsigned lower_levels = 3U - static_cast<unsigned>(level);
  return bit(static_cast<unsigned>(vtcr.granule_shift) +
             static_cast<unsigned>(vtcr.index_stride) * lower_levels);
}

std::uint64_t output_address_mask(const Vtcr& vtcr) noexcept {
  std::uint64_t mask = ((bit(48U) - 1U) >> vtcr.granule_shift)
                       << vtcr.granule_shift;
  if (vtcr.physical_address_bits > 48U && vtcr.granule == Granule::k64KiB) {
    mask |= std::uint64_t{0xFU} << 12U;
  }
  return mask;
}

std::uint64_t attributes_mask(const Vtcr& vtcr) noexcept {
  return ~(output_address_mask(vtcr) | kContiguousBit);
}

std::uint64_t extract_output_address(std::uint64_t descriptor,
                                     const Vtcr& vtcr) noexcept {
  std::uint64_t address = descriptor & output_address_mask(vtcr);
  if (vtcr.physical_address_bits > 48U && vtcr.granule == Granule::k64KiB) {
    address &= ~(std::uint64_t{0xFU} << 12U);
    address |= ((descriptor >> 12U) & std::uint64_t{0xFU}) << 48U;
  }
  return address;
}

void add_diagnostic(std::vector<Diagnostic>& diagnostics,
                    DiagnosticCode code, Severity severity,
                    std::uint16_t vmid, std::uint8_t level,
                    std::uint64_t table_pa, std::uint64_t ipa,
                    std::uint64_t pa, std::uint64_t descriptor,
                    std::string message) {
  Diagnostic diagnostic;
  diagnostic.code = code;
  diagnostic.severity = severity;
  diagnostic.vmid = vmid;
  diagnostic.level = level;
  diagnostic.table_pa = table_pa;
  diagnostic.ipa = ipa;
  diagnostic.pa = pa;
  diagnostic.descriptor = descriptor;
  diagnostic.message = std::move(message);
  diagnostics.push_back(std::move(diagnostic));
}

bool ranges_overlap(const std::vector<AddressRange>& ranges,
                    std::uint64_t address, std::uint64_t length) noexcept {
  for (const AddressRange& range : ranges) {
    if (range.overlaps(address, length)) {
      return true;
    }
  }
  return false;
}

bool ranges_contain(const std::vector<AddressRange>& ranges,
                    std::uint64_t address, std::uint64_t length) noexcept {
  for (const AddressRange& range : ranges) {
    if (range.contains(address, length)) {
      return true;
    }
  }
  return false;
}

bool same_mapping_attributes(const Mapping& lhs,
                             const Mapping& rhs) noexcept {
  return lhs.vmid == rhs.vmid && lhs.memattr == rhs.memattr &&
         lhs.memory_type == rhs.memory_type &&
         lhs.access.s2ap == rhs.access.s2ap &&
         lhs.access.readable == rhs.access.readable &&
         lhs.access.writable == rhs.access.writable &&
         lhs.access.el0_executable == rhs.access.el0_executable &&
         lhs.access.el1_executable == rhs.access.el1_executable &&
         lhs.contiguous == rhs.contiguous;
}

bool can_merge(const Mapping& current, const Mapping& next) noexcept {
  if (current.size != next.size || !same_mapping_attributes(current, next)) {
    return false;
  }
  if (add_overflows(current.ipa, current.size) ||
      add_overflows(current.pa, current.size)) {
    return false;
  }
  return current.ipa + current.size == next.ipa &&
         current.pa + current.size == next.pa;
}

std::vector<Mapping> sort_and_merge_mappings(
    std::vector<Mapping>& mappings, std::vector<Diagnostic>& diagnostics,
    bool detect_overlaps) {
  std::sort(mappings.begin(), mappings.end(),
            [](const Mapping& lhs, const Mapping& rhs) {
              if (lhs.ipa != rhs.ipa) {
                return lhs.ipa < rhs.ipa;
              }
              return lhs.pa < rhs.pa;
            });

  if (detect_overlaps) {
    std::uint64_t furthest_end = 0;
    for (const Mapping& current : mappings) {
      const bool end_overflows = add_overflows(current.ipa, current.size);
      if (!end_overflows && current.ipa < furthest_end) {
        add_diagnostic(
            diagnostics, DiagnosticCode::overlapping_ipa, Severity::error,
            current.vmid, current.level, 0, current.ipa, current.pa, 0,
            "reachable IPA ranges overlap");
      }
      if (!end_overflows && current.ipa + current.size > furthest_end) {
        furthest_end = current.ipa + current.size;
      }
    }
  }

  std::vector<Mapping> merged;
  merged.reserve(mappings.size());
  for (const Mapping& mapping : mappings) {
    if (!merged.empty() && can_merge(merged.back(), mapping)) {
      merged.back().size += mapping.size;
    } else {
      merged.push_back(mapping);
    }
  }
  return merged;
}

}  // namespace

bool AddressRange::empty() const noexcept { return size == 0; }

bool AddressRange::contains(std::uint64_t address,
                            std::uint64_t length) const noexcept {
  if (size == 0U || length > size || address < base) {
    return false;
  }
  return address - base <= size - length;
}

bool AddressRange::overlaps(std::uint64_t address,
                            std::uint64_t length) const noexcept {
  if (size == 0U || length == 0U) {
    return false;
  }
  if (base <= address) {
    return address - base < size;
  }
  return base - address < length;
}

const char* to_string(Granule granule) noexcept {
  switch (granule) {
    case Granule::k4KiB:
      return "4KB";
    case Granule::k16KiB:
      return "16KB";
    case Granule::k64KiB:
      return "64KB";
  }
  return "unknown";
}

const char* to_string(Severity severity) noexcept {
  switch (severity) {
    case Severity::warning:
      return "warning";
    case Severity::error:
      return "error";
  }
  return "unknown";
}

const char* to_string(DiagnosticCode code) noexcept {
  switch (code) {
    case DiagnosticCode::reserved_vtcr_bits:
      return "reserved_vtcr_bits";
    case DiagnosticCode::invalid_tg0:
      return "invalid_tg0";
    case DiagnosticCode::invalid_ps:
      return "invalid_ps";
    case DiagnosticCode::unsupported_ipa_width:
      return "unsupported_ipa_width";
    case DiagnosticCode::invalid_sl0:
      return "invalid_sl0";
    case DiagnosticCode::sl0_inconsistent:
      return "sl0_inconsistent";
    case DiagnosticCode::initial_table_count_invalid:
      return "initial_table_count_invalid";
    case DiagnosticCode::invalid_vttbr_address:
      return "invalid_vttbr_address";
    case DiagnosticCode::baddr_misaligned:
      return "baddr_misaligned";
    case DiagnosticCode::baddr_out_of_range:
      return "baddr_out_of_range";
    case DiagnosticCode::missing_table_page:
      return "missing_table_page";
    case DiagnosticCode::malformed_table_page:
      return "malformed_table_page";
    case DiagnosticCode::table_misaligned:
      return "table_misaligned";
    case DiagnosticCode::invalid_table_level:
      return "invalid_table_level";
    case DiagnosticCode::reserved_descriptor_bits:
      return "reserved_descriptor_bits";
    case DiagnosticCode::table_loop:
      return "table_loop";
    case DiagnosticCode::block_misaligned:
      return "block_misaligned";
    case DiagnosticCode::missing_access_flag:
      return "missing_access_flag";
    case DiagnosticCode::invalid_memattr:
      return "invalid_memattr";
    case DiagnosticCode::device_memory_rejected:
      return "device_memory_rejected";
    case DiagnosticCode::host_shared_writable:
      return "host_shared_writable";
    case DiagnosticCode::writable_executable:
      return "writable_executable";
    case DiagnosticCode::contiguous_unaligned:
      return "contiguous_unaligned";
    case DiagnosticCode::contiguous_incomplete:
      return "contiguous_incomplete";
    case DiagnosticCode::contiguous_attr_mismatch:
      return "contiguous_attr_mismatch";
    case DiagnosticCode::contiguous_pa_mismatch:
      return "contiguous_pa_mismatch";
    case DiagnosticCode::output_out_of_range:
      return "output_out_of_range";
    case DiagnosticCode::output_outside_allowed:
      return "output_outside_allowed";
    case DiagnosticCode::host_frame_overlap:
      return "host_frame_overlap";
    case DiagnosticCode::cross_tenant_overlap:
      return "cross_tenant_overlap";
    case DiagnosticCode::overlapping_ipa:
      return "overlapping_ipa";
    case DiagnosticCode::vmid_alias:
      return "vmid_alias";
  }
  return "unknown";
}

const char* to_string(MemoryType type) noexcept {
  switch (type) {
    case MemoryType::device:
      return "Device";
    case MemoryType::normal:
      return "Normal";
  }
  return "unknown";
}

bool VtcrDecodeResult::ok() const noexcept {
  return value.has_value() &&
         std::none_of(diagnostics.begin(), diagnostics.end(),
                      [](const Diagnostic& diagnostic) {
                        return diagnostic.severity == Severity::error;
                      });
}

bool VttbrDecodeResult::ok() const noexcept {
  return value.has_value() &&
         std::none_of(diagnostics.begin(), diagnostics.end(),
                      [](const Diagnostic& diagnostic) {
                        return diagnostic.severity == Severity::error;
                      });
}

bool VerificationReport::ok() const noexcept {
  return std::none_of(diagnostics.begin(), diagnostics.end(),
                      [](const Diagnostic& diagnostic) {
                        return diagnostic.severity == Severity::error;
                      });
}

bool VerificationReport::has_code(DiagnosticCode code) const noexcept {
  return std::any_of(diagnostics.begin(), diagnostics.end(),
                     [code](const Diagnostic& diagnostic) {
                       return diagnostic.code == code;
                     });
}

bool BatchVerificationReport::ok() const noexcept {
  if (!std::all_of(diagnostics.begin(), diagnostics.end(),
                   [](const Diagnostic& diagnostic) {
                     return diagnostic.severity != Severity::error;
                   })) {
    return false;
  }
  return std::all_of(reports.begin(), reports.end(),
                     [](const VerificationReport& report) {
                       return report.ok();
                     });
}

bool BatchVerificationReport::has_code(DiagnosticCode code) const noexcept {
  if (std::any_of(diagnostics.begin(), diagnostics.end(),
                  [code](const Diagnostic& diagnostic) {
                    return diagnostic.code == code;
                  })) {
    return true;
  }
  return std::any_of(reports.begin(), reports.end(),
                     [code](const VerificationReport& report) {
                       return report.has_code(code);
                     });
}

bool PhysicalPageStore::add_page(std::uint64_t pa, const std::uint8_t* data,
                                 std::size_t size) {
  if (data == nullptr || size == 0U || add_overflows(pa, size)) {
    return false;
  }
  for (const Page& page : pages_) {
    if (page.pa == pa) {
      return false;
    }
  }
  Page page;
  page.pa = pa;
  page.bytes.assign(data, data + size);
  pages_.push_back(std::move(page));
  return true;
}

bool PhysicalPageStore::add_page(std::uint64_t pa,
                                 const std::vector<std::uint8_t>& bytes) {
  return add_page(pa, bytes.data(), bytes.size());
}

const std::vector<std::uint8_t>* PhysicalPageStore::find_page(
    std::uint64_t pa) const noexcept {
  for (const Page& page : pages_) {
    if (page.pa == pa) {
      return &page.bytes;
    }
  }
  return nullptr;
}

std::size_t PhysicalPageStore::page_count() const noexcept {
  return pages_.size();
}

void PhysicalPageStore::clear() noexcept { pages_.clear(); }

VtcrDecodeResult decode_vtcr(std::uint64_t raw) {
  VtcrDecodeResult result;
  Vtcr vtcr;
  vtcr.raw = raw;
  vtcr.t0sz = static_cast<std::uint8_t>(raw & 0x3FU);
  vtcr.sl0 = static_cast<std::uint8_t>((raw >> 6U) & 0x3U);
  vtcr.irgn0 = static_cast<std::uint8_t>((raw >> 8U) & 0x3U);
  vtcr.orgn0 = static_cast<std::uint8_t>((raw >> 10U) & 0x3U);
  vtcr.sh0 = static_cast<std::uint8_t>((raw >> 12U) & 0x3U);
  vtcr.ps = static_cast<std::uint8_t>((raw >> 16U) & 0x7U);
  vtcr.vs = static_cast<std::uint8_t>((raw >> 19U) & 0x1U);
  vtcr.ha = ((raw >> 21U) & 0x1U) != 0U;
  vtcr.hd = ((raw >> 22U) & 0x1U) != 0U;

  const std::uint64_t reserved_mask =
      0xFFFFFFFF00000000ULL | 0x7F800000ULL | (1ULL << 20U);
  if ((raw & reserved_mask) != 0U) {
    add_diagnostic(result.diagnostics, DiagnosticCode::reserved_vtcr_bits,
                   Severity::error, 0, 0, 0, 0, 0, raw,
                   "VTCR_EL2 has nonzero RES0 bits");
  }

  const std::uint8_t tg0 = static_cast<std::uint8_t>((raw >> 14U) & 0x3U);
  switch (tg0) {
    case 0U:
      vtcr.granule = Granule::k4KiB;
      break;
    case 1U:
      vtcr.granule = Granule::k64KiB;
      break;
    case 2U:
      vtcr.granule = Granule::k16KiB;
      break;
    default:
      vtcr.granule = Granule::k4KiB;
      add_diagnostic(result.diagnostics, DiagnosticCode::invalid_tg0,
                     Severity::error, 0, 0, 0, 0, 0, raw,
                     "VTCR_EL2.TG0 uses the reserved encoding");
      break;
  }

  static constexpr std::array<std::uint8_t, 8> kPsBits = {
      32U, 36U, 40U, 42U, 44U, 48U, 52U, 0U};
  vtcr.physical_address_bits = kPsBits[vtcr.ps];
  if (vtcr.physical_address_bits == 0U) {
    add_diagnostic(result.diagnostics, DiagnosticCode::invalid_ps,
                   Severity::error, 0, 0, 0, 0, 0, raw,
                   "VTCR_EL2.PS uses an unsupported encoding");
  }

  vtcr.granule_shift = granule_shift(vtcr.granule);
  vtcr.index_stride = index_stride(vtcr.granule);
  vtcr.entries_per_table =
      static_cast<std::uint32_t>(granule_bytes(vtcr.granule) / 8U);

  if (vtcr.t0sz >= 64U) {
    vtcr.input_address_bits = 0U;
  } else {
    vtcr.input_address_bits = static_cast<std::uint8_t>(64U - vtcr.t0sz);
  }
  if (vtcr.input_address_bits < 32U || vtcr.input_address_bits > 52U) {
    add_diagnostic(result.diagnostics,
                   DiagnosticCode::unsupported_ipa_width, Severity::error, 0,
                   0, 0, 0, 0, raw,
                   "VTCR_EL2.T0SZ does not describe a 32..52-bit IPA");
  }

  const int sl0_base = vtcr.granule == Granule::k4KiB ? 2 : 3;
  const int start_level =
      sl0_base - static_cast<int>(vtcr.sl0);
  if (start_level < 0 || start_level > 3) {
    add_diagnostic(result.diagnostics, DiagnosticCode::invalid_sl0,
                   Severity::error, 0, 0, 0, 0, 0, raw,
                   "VTCR_EL2.SL0 selects an invalid start level");
    vtcr.initial_level = 0U;
  } else {
    vtcr.initial_level = static_cast<std::uint8_t>(start_level);
  }

  int required_level = -1;
  int concatenation_bits = 0;
  const int input_bits = static_cast<int>(vtcr.input_address_bits);
  for (int level = 2; level >= 0; --level) {
    const int span =
        static_cast<int>(vtcr.granule_shift) +
        static_cast<int>(vtcr.index_stride) * (4 - level);
    const int extra = input_bits - span;
    if (extra <= 4) {
      required_level = level;
      concatenation_bits = extra > 0 ? extra : 0;
      break;
    }
  }

  if (required_level < 0) {
    add_diagnostic(result.diagnostics,
                   DiagnosticCode::initial_table_count_invalid,
                   Severity::error, 0, 0, 0, 0, 0, raw,
                   "IPA width cannot be represented by 1..16 initial pages");
  } else {
    const std::uint8_t table_count =
        static_cast<std::uint8_t>(1U << concatenation_bits);
    vtcr.initial_table_count = table_count;
    if (start_level >= 0 && start_level != required_level) {
      add_diagnostic(result.diagnostics, DiagnosticCode::sl0_inconsistent,
                     Severity::error, 0, 0, 0, 0, 0, raw,
                     "VTCR_EL2.SL0 does not match T0SZ");
    }
    vtcr.initial_table_bytes =
        static_cast<std::uint64_t>(table_count) *
        granule_bytes(vtcr.granule);
    vtcr.baddr_alignment = vtcr.initial_table_bytes;
    if (vtcr.physical_address_bits > 48U &&
        vtcr.initial_table_bytes < 8U * granule_bytes(vtcr.granule)) {
      vtcr.baddr_alignment = 64U;
    }
    vtcr.baddr_mask = ~(vtcr.baddr_alignment - 1U);
  }

  result.value = vtcr;
  return result;
}

VttbrDecodeResult decode_vttbr(std::uint64_t raw, const Vtcr& vtcr) {
  VttbrDecodeResult result;
  Vttbr vttbr;
  vttbr.raw = raw;
  vttbr.cnp = (raw & 1U) != 0U;
  vttbr.vmid = static_cast<std::uint16_t>(raw >> 48U);
  if (vtcr.vs == 0U) {
    vttbr.vmid = static_cast<std::uint16_t>(vttbr.vmid & 0x00FFU);
  }

  if (vtcr.physical_address_bits > 48U) {
    vttbr.baddr = raw & 0x0000FFFFFFFFFFC0ULL;
    vttbr.baddr |= ((raw >> 2U) & 0xFULL) << 48U;
  } else {
    vttbr.baddr = raw & 0x0000FFFFFFFFFFFEULL;
  }

  if ((vttbr.baddr & 1U) != 0U) {
    add_diagnostic(result.diagnostics, DiagnosticCode::invalid_vttbr_address,
                   Severity::error, vttbr.vmid, 0, 0, 0, vttbr.baddr, raw,
                   "VTTBR_EL2.BADDR has a nonzero low address bit");
  }

  const std::uint8_t pa_bits = vtcr.physical_address_bits;
  if (pa_bits >= 64U) {
    add_diagnostic(result.diagnostics, DiagnosticCode::invalid_vttbr_address,
                   Severity::error, vttbr.vmid, 0, 0, 0, vttbr.baddr, raw,
                   "VTCR_EL2.PS cannot address a 64-bit PA space");
  } else if ((vttbr.baddr >> pa_bits) != 0U) {
    add_diagnostic(result.diagnostics, DiagnosticCode::baddr_out_of_range,
                   Severity::error, vttbr.vmid, 0, 0, 0, vttbr.baddr, raw,
                   "VTTBR_EL2.BADDR lies outside the configured PA space");
  }

  if (vtcr.baddr_alignment == 0U ||
      (vttbr.baddr & (vtcr.baddr_alignment - 1U)) != 0U) {
    add_diagnostic(result.diagnostics, DiagnosticCode::baddr_misaligned,
                   Severity::error, vttbr.vmid, 0, 0, 0, vttbr.baddr, raw,
                   "VTTBR_EL2.BADDR is not aligned to the initial table");
  }

  const std::uint64_t limit = input_address_limit(pa_bits);
  if (add_overflows(vttbr.baddr, vtcr.initial_table_bytes) ||
      vttbr.baddr + vtcr.initial_table_bytes > limit) {
    add_diagnostic(result.diagnostics, DiagnosticCode::baddr_out_of_range,
                   Severity::error, vttbr.vmid, 0, 0, 0, vttbr.baddr, raw,
                   "the initial translation table extends beyond the PA space");
  }

  result.value = vttbr;
  return result;
}

std::uint64_t read_little_endian_u64(const std::uint8_t* data) noexcept {
  std::uint64_t value = 0;
  for (unsigned index = 0; index < 8U; ++index) {
    value |= static_cast<std::uint64_t>(data[index]) << (index * 8U);
  }
  return value;
}

void write_little_endian_u64(std::uint8_t* data,
                             std::uint64_t value) noexcept {
  for (unsigned index = 0; index < 8U; ++index) {
    data[index] = static_cast<std::uint8_t>(
        (value >> (index * 8U)) & std::uint64_t{0xFF});
  }
}

namespace {

class Walker {
 public:
  Walker(const Vtcr& vtcr, const Vttbr& vttbr,
         const PhysicalPageStore& pages, const ValidationPolicy& policy,
         VerificationReport& report)
      : vtcr_(vtcr),
        vttbr_(vttbr),
        pages_(pages),
        policy_(policy),
        report_(report) {}

  void run() {
    const std::uint64_t root_size = granule_bytes(vtcr_.granule);
    const std::uint64_t root_span =
        static_cast<std::uint64_t>(vtcr_.entries_per_table) *
        entry_size(vtcr_.initial_level, vtcr_);

    for (std::uint8_t index = 0; index < vtcr_.initial_table_count; ++index) {
      const std::uint64_t table_pa =
          vttbr_.baddr +
          static_cast<std::uint64_t>(index) * root_size;
      const std::uint64_t table_ipa =
          static_cast<std::uint64_t>(index) * root_span;
      if (table_ipa >= input_address_limit(vtcr_.input_address_bits)) {
        break;
      }
      if (!walk_table(table_pa, vtcr_.initial_level, table_ipa)) {
        continue;
      }
    }
  }

 private:
  bool walk_table(std::uint64_t table_pa, std::uint8_t level,
                  std::uint64_t table_ipa) {
    const std::vector<std::uint8_t>* page = pages_.find_page(table_pa);
    if (page == nullptr) {
      add_diagnostic(report_.diagnostics, DiagnosticCode::missing_table_page,
                     Severity::error, vttbr_.vmid, level, table_pa, table_ipa,
                     0, 0, "translation table page is absent from the image");
      return false;
    }
    const std::uint64_t expected_size = granule_bytes(vtcr_.granule);
    if (page->size() != expected_size) {
      add_diagnostic(report_.diagnostics,
                     DiagnosticCode::malformed_table_page, Severity::error,
                     vttbr_.vmid, level, table_pa, table_ipa, 0, 0,
                     "translation table page has the wrong granule size");
      return false;
    }

    if (std::find(stack_.begin(), stack_.end(), table_pa) != stack_.end()) {
      add_diagnostic(report_.diagnostics, DiagnosticCode::table_loop,
                     Severity::error, vttbr_.vmid, level, table_pa, table_ipa,
                     0, 0, "translation table loop detected");
      return false;
    }
    if (stack_.size() >= 4U) {
      add_diagnostic(report_.diagnostics, DiagnosticCode::invalid_table_level,
                     Severity::error, vttbr_.vmid, level, table_pa, table_ipa,
                     0, 0, "translation table walk exceeds four levels");
      return false;
    }

    stack_.push_back(table_pa);
    const std::uint64_t mapping_size = entry_size(level, vtcr_);
    std::vector<std::uint64_t> entries;
    entries.reserve(vtcr_.entries_per_table);

    for (std::uint32_t index = 0; index < vtcr_.entries_per_table; ++index) {
      const std::uint64_t offset = static_cast<std::uint64_t>(index) * 8U;
      const std::uint64_t descriptor =
          read_little_endian_u64(page->data() + offset);
      entries.push_back(descriptor);

      const std::uint64_t ipa =
          table_ipa + static_cast<std::uint64_t>(index) * mapping_size;
      if (ipa >= input_address_limit(vtcr_.input_address_bits)) {
        continue;
      }

      if ((descriptor & 1U) == 0U) {
        continue;
      }

      const bool table_descriptor =
          level < 3U && (descriptor & 2U) != 0U;
      if (table_descriptor) {
        if (!validate_table_descriptor(descriptor, level, table_pa, ipa)) {
          continue;
        }
        const std::uint64_t next_pa =
            extract_output_address(descriptor, vtcr_);
        walk_table(next_pa, static_cast<std::uint8_t>(level + 1U), ipa);
      } else {
        validate_leaf(descriptor, level, table_pa, ipa);
      }
    }

    if (policy_.enforce_contiguous) {
      validate_contiguous(entries, level, table_pa, table_ipa, mapping_size);
    }
    stack_.pop_back();
    return true;
  }

  bool validate_table_descriptor(std::uint64_t descriptor,
                                 std::uint8_t level,
                                 std::uint64_t table_pa,
                                 std::uint64_t ipa) {
    const std::uint64_t next_pa =
        extract_output_address(descriptor, vtcr_);
    const std::uint64_t alignment = granule_bytes(vtcr_.granule);

    std::uint64_t reserved = 0;
    if (vtcr_.physical_address_bits > 48U &&
        vtcr_.granule == Granule::k64KiB) {
      reserved = descriptor & 0xFFF0000000000000ULL;
      reserved |= descriptor & 0x0000000000000FFCULL;
    } else {
      reserved = descriptor & 0xFFFF000000000000ULL;
      reserved |= descriptor & ((bit(vtcr_.granule_shift) - 1U) & ~3ULL);
    }
    if (reserved != 0U) {
      add_diagnostic(report_.diagnostics,
                     DiagnosticCode::reserved_descriptor_bits,
                     Severity::error, vttbr_.vmid, level, table_pa, ipa,
                     next_pa, descriptor,
                     "stage-2 table descriptor has nonzero reserved bits");
    }

    if ((next_pa & (alignment - 1U)) != 0U) {
      add_diagnostic(report_.diagnostics, DiagnosticCode::table_misaligned,
                     Severity::error, vttbr_.vmid, level, table_pa, ipa,
                     next_pa, descriptor,
                     "next-level table address is not granule aligned");
      return false;
    }
    if (vtcr_.physical_address_bits < 64U) {
      const std::uint64_t limit = input_address_limit(
          vtcr_.physical_address_bits);
      if ((next_pa >> vtcr_.physical_address_bits) != 0U ||
          add_overflows(next_pa, alignment) ||
          next_pa + alignment > limit) {
        add_diagnostic(report_.diagnostics,
                       DiagnosticCode::baddr_out_of_range, Severity::error,
                       vttbr_.vmid, level, table_pa, ipa, next_pa, descriptor,
                       "next-level table lies outside the PA space");
        return false;
      }
    }
    return true;
  }

  void validate_leaf(std::uint64_t descriptor, std::uint8_t level,
                     std::uint64_t table_pa, std::uint64_t ipa) {
    const bool is_block = level < 3U;
    if (level == 3U && (descriptor & 2U) == 0U) {
      add_diagnostic(report_.diagnostics,
                     DiagnosticCode::invalid_table_level, Severity::error,
                     vttbr_.vmid, level, table_pa, ipa, descriptor, descriptor,
                     "level 3 descriptor is not a page descriptor");
      return;
    }
    if (level == 0U && is_block) {
      add_diagnostic(report_.diagnostics,
                     DiagnosticCode::invalid_table_level, Severity::error,
                     vttbr_.vmid, level, table_pa, ipa, descriptor, descriptor,
                     "block descriptor is not valid at level 0");
      return;
    }

    const std::uint64_t size = entry_size(level, vtcr_);
    const std::uint64_t pa = extract_output_address(descriptor, vtcr_);
    if ((pa & (size - 1U)) != 0U) {
      add_diagnostic(report_.diagnostics, DiagnosticCode::block_misaligned,
                     Severity::error, vttbr_.vmid, level, table_pa, ipa, pa,
                     descriptor,
                     is_block
                         ? "block output address is not aligned to block size"
                         : "page output address is not granule aligned");
    }

    const std::uint64_t limit = input_address_limit(
        vtcr_.physical_address_bits);
    if (vtcr_.physical_address_bits < 64U &&
        (add_overflows(pa, size) || pa + size > limit)) {
      add_diagnostic(report_.diagnostics,
                     DiagnosticCode::output_out_of_range, Severity::error,
                     vttbr_.vmid, level, table_pa, ipa, pa, descriptor,
                     "leaf output range exceeds VTCR_EL2.PS");
    }

    if (policy_.require_access_flag && (descriptor & kAfBit) == 0U) {
      add_diagnostic(report_.diagnostics,
                     DiagnosticCode::missing_access_flag, Severity::error,
                     vttbr_.vmid, level, table_pa, ipa, pa, descriptor,
                     "leaf descriptor has AF=0");
    }

    const std::uint8_t memattr =
        static_cast<std::uint8_t>((descriptor >> 2U) & 0xFU);
    constexpr std::uint16_t kKnownMemattrMask = 0xFFFFU;
    if ((kKnownMemattrMask & (1U << memattr)) == 0U) {
      add_diagnostic(report_.diagnostics, DiagnosticCode::invalid_memattr,
                     Severity::error, vttbr_.vmid, level, table_pa, ipa, pa,
                     descriptor, "stage-2 MemAttr encoding is reserved");
    }
    const MemoryType memory_type =
        memattr < 4U ? MemoryType::device : MemoryType::normal;
    if (memory_type == MemoryType::device && !policy_.allow_device_memory) {
      add_diagnostic(report_.diagnostics,
                     DiagnosticCode::device_memory_rejected,
                     Severity::error, vttbr_.vmid, level, table_pa, ipa, pa,
                     descriptor,
                     "Device memory is disabled by the validation policy");
    }
    if ((memory_type == MemoryType::device &&
         ranges_overlap(policy_.expected_normal_pa, pa, size)) ||
        (memory_type == MemoryType::normal &&
         ranges_overlap(policy_.expected_device_pa, pa, size))) {
      add_diagnostic(
          report_.diagnostics, DiagnosticCode::invalid_memattr, Severity::error,
          vttbr_.vmid, level, table_pa, ipa, pa, descriptor,
          "Device/Normal MemAttr conflicts with the expected physical region");
    }

    AccessPermissions access;
    access.s2ap = static_cast<std::uint8_t>((descriptor >> 6U) & 0x3U);
    access.readable = (access.s2ap & 1U) != 0U;
    access.writable = (access.s2ap & 2U) != 0U;
    const std::uint8_t xn =
        static_cast<std::uint8_t>((descriptor >> 53U) & 0x3U);
    access.el0_executable = xn == 0U || xn == 1U;
    access.el1_executable = xn == 0U || xn == 3U;

    if (access.writable && (access.el0_executable || access.el1_executable) &&
        policy_.enforce_wxorx) {
      add_diagnostic(report_.diagnostics,
                     DiagnosticCode::writable_executable, Severity::error,
                     vttbr_.vmid, level, table_pa, ipa, pa, descriptor,
                     "writable stage-2 mapping grants execution");
    }
    if (ranges_overlap(policy_.host_reserved, pa, size)) {
      add_diagnostic(report_.diagnostics,
                     DiagnosticCode::host_frame_overlap, Severity::error,
                     vttbr_.vmid, level, table_pa, ipa, pa, descriptor,
                     "leaf output overlaps an EL2 host-reserved frame");
    }
    if (ranges_overlap(policy_.forbidden_pa, pa, size)) {
      add_diagnostic(report_.diagnostics,
                     DiagnosticCode::cross_tenant_overlap, Severity::error,
                     vttbr_.vmid, level, table_pa, ipa, pa, descriptor,
                     "leaf output overlaps a foreign tenant frame");
    }
    if (!policy_.allowed_pa.empty() &&
        !ranges_contain(policy_.allowed_pa, pa, size)) {
      add_diagnostic(report_.diagnostics,
                     DiagnosticCode::output_outside_allowed, Severity::error,
                     vttbr_.vmid, level, table_pa, ipa, pa, descriptor,
                     "leaf output is outside the tenant's owned PA ranges");
    }
    if (policy_.enforce_host_shared_read_only &&
        ranges_overlap(policy_.host_shared, pa, size) && access.writable) {
      add_diagnostic(report_.diagnostics,
                     DiagnosticCode::host_shared_writable, Severity::error,
                     vttbr_.vmid, level, table_pa, ipa, pa, descriptor,
                     "host-shared memory must be read-only");
    }

    Mapping mapping;
    mapping.vmid = vttbr_.vmid;
    mapping.ipa = ipa;
    mapping.pa = pa;
    mapping.size = size;
    mapping.level = level;
    mapping.memattr = memattr;
    mapping.memory_type = memory_type;
    mapping.access = access;
    mapping.contiguous = (descriptor & kContiguousBit) != 0U;
    report_.mappings.push_back(mapping);
  }

  void validate_contiguous(const std::vector<std::uint64_t>& entries,
                           std::uint8_t level, std::uint64_t table_pa,
                           std::uint64_t table_ipa,
                           std::uint64_t mapping_size) {
    constexpr std::size_t kGroupSize = 16U;
    if (entries.size() < kGroupSize) {
      return;
    }
    for (std::size_t index = 0; index < entries.size(); ++index) {
      if ((entries[index] & kContiguousBit) == 0U) {
        continue;
      }
      const std::uint64_t ipa =
          table_ipa + static_cast<std::uint64_t>(index) * mapping_size;
      if (index % kGroupSize != 0U) {
        add_diagnostic(
            report_.diagnostics, DiagnosticCode::contiguous_unaligned,
            Severity::error, vttbr_.vmid, level, table_pa, ipa,
            extract_output_address(entries[index], vtcr_), entries[index],
            "Contiguous bit is set on an entry that is not 16-entry aligned");
        continue;
      }
      if (index + kGroupSize > entries.size()) {
        add_diagnostic(
            report_.diagnostics, DiagnosticCode::contiguous_incomplete,
            Severity::error, vttbr_.vmid, level, table_pa, ipa,
            extract_output_address(entries[index], vtcr_), entries[index],
            "Contiguous group does not contain 16 entries");
        continue;
      }

      const std::uint64_t first_attributes =
          entries[index] & attributes_mask(vtcr_);
      const std::uint64_t first_pa =
          extract_output_address(entries[index], vtcr_);
      bool group_valid = true;

      for (std::size_t member = 0; member < kGroupSize; ++member) {
        const std::uint64_t descriptor = entries[index + member];
        const std::uint64_t member_ipa =
            ipa + static_cast<std::uint64_t>(member) * mapping_size;
        const bool member_is_table =
            level < 3U && (descriptor & 2U) != 0U;
        if ((descriptor & 1U) == 0U || member_is_table ||
            (descriptor & kContiguousBit) == 0U) {
          add_diagnostic(
              report_.diagnostics, DiagnosticCode::contiguous_incomplete,
              Severity::error, vttbr_.vmid, level, table_pa, member_ipa,
              extract_output_address(descriptor, vtcr_), descriptor,
              "Contiguous group member is not a contiguous leaf");
          group_valid = false;
          break;
        }
        if ((descriptor & attributes_mask(vtcr_)) != first_attributes) {
          add_diagnostic(
              report_.diagnostics, DiagnosticCode::contiguous_attr_mismatch,
              Severity::error, vttbr_.vmid, level, table_pa, member_ipa,
              extract_output_address(descriptor, vtcr_), descriptor,
              "Contiguous group members have different attributes");
          group_valid = false;
          break;
        }
        const std::uint64_t expected_pa =
            first_pa + static_cast<std::uint64_t>(member) * mapping_size;
        if (extract_output_address(descriptor, vtcr_) != expected_pa) {
          add_diagnostic(
              report_.diagnostics, DiagnosticCode::contiguous_pa_mismatch,
              Severity::error, vttbr_.vmid, level, table_pa, member_ipa,
              extract_output_address(descriptor, vtcr_), descriptor,
              "Contiguous group physical addresses are not consecutive");
          group_valid = false;
          break;
        }
      }
      if (!group_valid) {
        continue;
      }
      index += kGroupSize - 1U;
    }
  }

  const Vtcr& vtcr_;
  const Vttbr& vttbr_;
  const PhysicalPageStore& pages_;
  const ValidationPolicy& policy_;
  VerificationReport& report_;
  std::vector<std::uint64_t> stack_;
};

std::vector<AddressRange> combine_allowed_ranges(
    const ValidationPolicy& policy, const VmImage& image) {
  std::vector<AddressRange> allowed = policy.allowed_pa;
  allowed.insert(allowed.end(), image.owned_pa.begin(), image.owned_pa.end());
  return allowed;
}

}  // namespace

VerificationReport verify_stage2(const VmImage& image,
                                 const PhysicalPageStore& pages,
                                 const ValidationPolicy& policy) {
  VerificationReport report;
  report.name = image.name;

  VtcrDecodeResult vtcr_result = decode_vtcr(image.vtcr);
  for (const Diagnostic& diagnostic : vtcr_result.diagnostics) {
    report.diagnostics.push_back(diagnostic);
  }
  if (!vtcr_result.value.has_value()) {
    return report;
  }
  report.vtcr = vtcr_result.value;

  VttbrDecodeResult vttbr_result =
      decode_vttbr(image.vttbr, *vtcr_result.value);
  for (const Diagnostic& diagnostic : vttbr_result.diagnostics) {
    report.diagnostics.push_back(diagnostic);
  }
  if (!vttbr_result.value.has_value()) {
    return report;
  }
  report.vttbr = vttbr_result.value;

  if (!vtcr_result.ok() || !vttbr_result.ok()) {
    return report;
  }

  ValidationPolicy effective_policy = policy;
  effective_policy.allowed_pa = combine_allowed_ranges(policy, image);
  std::vector<Mapping> mappings;
  {
    VerificationReport walk_report;
    walk_report.name = report.name;
    walk_report.vtcr = report.vtcr;
    walk_report.vttbr = report.vttbr;
    Walker walker(*vtcr_result.value, *vttbr_result.value, pages,
                  effective_policy, walk_report);
    walker.run();
    mappings = std::move(walk_report.mappings);
    report.diagnostics.insert(report.diagnostics.end(),
                              walk_report.diagnostics.begin(),
                              walk_report.diagnostics.end());
  }
  report.mappings =
      sort_and_merge_mappings(mappings, report.diagnostics,
                              effective_policy.detect_overlapping_mappings);
  return report;
}

BatchVerificationReport verify_stage2_batch(
    const std::vector<VmImage>& images, const PhysicalPageStore& pages,
    const ValidationPolicy& policy) {
  BatchVerificationReport batch;
  batch.reports.reserve(images.size());

  for (std::size_t index = 0; index < images.size(); ++index) {
    ValidationPolicy image_policy = policy;
    for (std::size_t other = 0; other < images.size(); ++other) {
      if (other == index) {
        continue;
      }
      image_policy.forbidden_pa.insert(image_policy.forbidden_pa.end(),
                                       images[other].owned_pa.begin(),
                                       images[other].owned_pa.end());
    }
    batch.reports.push_back(
        verify_stage2(images[index], pages, image_policy));
  }

  std::map<std::uint16_t, std::size_t> first_vmid;
  for (std::size_t index = 0; index < batch.reports.size(); ++index) {
    VerificationReport& report = batch.reports[index];
    if (!report.vttbr.has_value()) {
      continue;
    }
    const std::uint16_t vmid = report.vttbr->vmid;
    const auto inserted = first_vmid.emplace(vmid, index);
    if (!inserted.second) {
      const std::string message =
          "VMID " + std::to_string(vmid) +
          " is already used by another active VM image";
      add_diagnostic(report.diagnostics, DiagnosticCode::vmid_alias,
                     Severity::error, vmid, 0, 0, 0, 0, 0, message);
      add_diagnostic(batch.diagnostics, DiagnosticCode::vmid_alias,
                     Severity::error, vmid, 0, 0, 0, 0, 0, message);
    }
    auto& merged = batch.mappings_by_vmid[vmid];
    merged.insert(merged.end(), report.mappings.begin(),
                  report.mappings.end());
  }

  for (auto& entry : batch.mappings_by_vmid) {
    entry.second = sort_and_merge_mappings(
        entry.second, batch.diagnostics,
        policy.detect_overlapping_mappings);
  }

  for (std::size_t left = 0; left < batch.reports.size(); ++left) {
    const VerificationReport& lhs = batch.reports[left];
    if (!lhs.vttbr.has_value()) {
      continue;
    }
    for (std::size_t right = left + 1U; right < batch.reports.size();
         ++right) {
      const VerificationReport& rhs = batch.reports[right];
      if (!rhs.vttbr.has_value() || lhs.vttbr->vmid == rhs.vttbr->vmid) {
        continue;
      }
      bool overlap = false;
      for (const Mapping& lhs_mapping : lhs.mappings) {
        for (const Mapping& rhs_mapping : rhs.mappings) {
          if (AddressRange{rhs_mapping.pa, rhs_mapping.size}.overlaps(
                  lhs_mapping.pa, lhs_mapping.size)) {
            overlap = true;
            break;
          }
        }
        if (overlap) {
          break;
        }
      }
      if (overlap) {
        const std::string message =
            "VMIDs " + std::to_string(lhs.vttbr->vmid) + " and " +
            std::to_string(rhs.vttbr->vmid) +
            " map overlapping physical frames";
        add_diagnostic(batch.diagnostics,
                       DiagnosticCode::cross_tenant_overlap, Severity::error,
                       0, 0, 0, 0, 0, 0, message);
      }
    }
  }

  return batch;
}

}  // namespace arm64::stage2
