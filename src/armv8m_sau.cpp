#include "armv8m_sau.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace armv8m {
namespace {

constexpr std::uint64_t kAddressSpaceEnd = 0x100000000ull;

Diagnostic make_diagnostic(DiagnosticSeverity severity, DiagnosticCode code,
                           std::uint32_t region_index, std::uint32_t address,
                           std::string message) {
  Diagnostic diagnostic;
  diagnostic.severity = severity;
  diagnostic.code = code;
  diagnostic.region_index = region_index;
  diagnostic.address = address;
  diagnostic.message = std::move(message);
  return diagnostic;
}

int security_rank(SecurityState state) noexcept {
  switch (state) {
    case SecurityState::NS:
      return 0;
    case SecurityState::NSC:
      return 1;
    case SecurityState::S:
      return 2;
    case SecurityState::Exempt:
      return 3;
  }
  return 0;
}

int security_rank(IdauState state) noexcept {
  switch (state) {
    case IdauState::NS:
      return 0;
    case IdauState::NSC:
      return 1;
    case IdauState::S:
      return 2;
    case IdauState::Exempt:
      return 3;
  }
  return 0;
}

SecurityState to_security_state(IdauState state) noexcept {
  switch (state) {
    case IdauState::NS:
      return SecurityState::NS;
    case IdauState::NSC:
      return SecurityState::NSC;
    case IdauState::S:
      return SecurityState::S;
    case IdauState::Exempt:
      return SecurityState::Exempt;
  }
  return SecurityState::NS;
}

struct SauLookup {
  SecurityState state{SecurityState::S};
  std::uint8_t region{0};
  bool region_valid{false};
};

SauLookup lookup_sau(const SauConfig& sau, std::uint32_t address) noexcept {
  SauLookup result;
  if (!sau.enabled) {
    result.state = sau.all_ns ? SecurityState::NS : SecurityState::S;
    return result;
  }

  bool found = false;
  for (const SauRegion& region : sau.regions) {
    if (!region.contains(address)) {
      continue;
    }
    const SecurityState candidate =
        region.nsc ? SecurityState::NSC : SecurityState::S;
    if (!found || security_rank(candidate) > security_rank(result.state) ||
        (security_rank(candidate) == security_rank(result.state) &&
         region.index < result.region)) {
      result.state = candidate;
      result.region = region.index;
      result.region_valid = true;
      found = true;
    }
  }

  if (!found) {
    result.state = sau.all_ns ? SecurityState::NS : SecurityState::S;
  }
  return result;
}

struct IdauLookup {
  IdauState state{IdauState::NS};
  std::uint8_t region{0};
  bool region_valid{false};
};

IdauLookup lookup_idau(const IdauConfig& idau, std::uint32_t address) noexcept {
  IdauLookup result;
  result.state = idau.default_state;
  result.region = idau.default_region;
  result.region_valid = idau.default_region_valid;

  bool found = false;
  for (const IdauRegion& region : idau.regions) {
    if (!region.contains(address)) {
      continue;
    }
    if (!found || security_rank(region.state) > security_rank(result.state) ||
        (security_rank(region.state) == security_rank(result.state) &&
         region.region < result.region)) {
      result.state = region.state;
      result.region = region.region;
      result.region_valid = true;
      found = true;
    }
  }
  return result;
}

struct MpuLookup {
  MpuPermissions permissions{};
  std::uint8_t region{0};
  bool region_valid{false};
};

MpuLookup lookup_mpu(const MpuConfig& mpu, std::uint32_t address,
                     bool secure, Privilege privilege) noexcept {
  MpuLookup result;
  if (!mpu.enabled) {
    result.permissions = MpuPermissions{true, true, true};
    return result;
  }

  const MpuRegion* best = nullptr;
  for (const MpuRegion& region : mpu.regions) {
    if (region.secure != secure || !region.contains(address)) {
      continue;
    }
    if (best == nullptr || region.number >= best->number) {
      best = &region;
    }
  }

  if (best != nullptr) {
    result.permissions =
        privilege == Privilege::Privileged ? best->privileged
                                           : best->unprivileged;
    result.region = best->number;
    result.region_valid = true;
    return result;
  }

  if (mpu.background_region_enabled &&
      privilege == Privilege::Privileged) {
    result.permissions = MpuPermissions{true, true, true};
    return result;
  }

  result.permissions = MpuPermissions{false, false, false};
  return result;
}

std::vector<std::uint64_t> attribution_boundaries(const SauConfig& sau,
                                                  const IdauConfig& idau) {
  std::vector<std::uint64_t> boundaries;
  boundaries.reserve(2 + sau.regions.size() * 2 + idau.regions.size() * 2);
  boundaries.push_back(0);
  boundaries.push_back(kAddressSpaceEnd);

  if (sau.enabled) {
    for (const SauRegion& region : sau.regions) {
      boundaries.push_back(region.base);
      boundaries.push_back(static_cast<std::uint64_t>(region.limit) + 1u);
    }
  }
  for (const IdauRegion& region : idau.regions) {
    boundaries.push_back(region.base);
    boundaries.push_back(static_cast<std::uint64_t>(region.limit) + 1u);
  }

  std::sort(boundaries.begin(), boundaries.end());
  boundaries.erase(std::unique(boundaries.begin(), boundaries.end()),
                   boundaries.end());
  return boundaries;
}

bool overlaps(std::uint64_t first_begin, std::uint64_t first_end,
              std::uint64_t second_begin, std::uint64_t second_end) noexcept {
  return first_begin < second_end && second_begin < first_end;
}

}  // namespace

bool SauParseResult::has_overlap() const noexcept {
  return std::any_of(diagnostics.begin(), diagnostics.end(),
                     [](const Diagnostic& diagnostic) {
                       return diagnostic.code ==
                              DiagnosticCode::OverlappingSauRegions;
                     });
}

bool SauParseResult::has_errors() const noexcept {
  return std::any_of(diagnostics.begin(), diagnostics.end(),
                     [](const Diagnostic& diagnostic) {
                       return diagnostic.severity == DiagnosticSeverity::Error;
                     });
}

std::uint32_t load_le32(const std::uint8_t* bytes) noexcept {
  return static_cast<std::uint32_t>(bytes[0]) |
         (static_cast<std::uint32_t>(bytes[1]) << 8u) |
         (static_cast<std::uint32_t>(bytes[2]) << 16u) |
         (static_cast<std::uint32_t>(bytes[3]) << 24u);
}

void store_le32(std::uint8_t* bytes, std::uint32_t value) noexcept {
  bytes[0] = static_cast<std::uint8_t>(value);
  bytes[1] = static_cast<std::uint8_t>(value >> 8u);
  bytes[2] = static_cast<std::uint8_t>(value >> 16u);
  bytes[3] = static_cast<std::uint8_t>(value >> 24u);
}

std::uint32_t sau_ctrl_word(bool enable, bool all_ns) noexcept {
  return (enable ? kSauCtrlEnable : 0u) |
         (all_ns ? kSauCtrlAllNs : 0u);
}

std::uint32_t sau_type_word(std::uint8_t sregion) noexcept {
  return sregion;
}

std::uint32_t sau_rbar_word(std::uint32_t base) noexcept {
  return base & kSauAddressMask;
}

std::uint32_t sau_rlar_word(std::uint32_t limit, bool nsc,
                            bool enable) noexcept {
  return (limit & kSauAddressMask) | (nsc ? kSauRlarNsc : 0u) |
         (enable ? kSauRlarEnable : 0u);
}

SauParseResult parse_sau_registers(
    std::uint32_t ctrl, std::uint32_t type,
    const std::vector<RawSauRegion>& registers) {
  SauParseResult result;
  result.config.enabled = (ctrl & kSauCtrlEnable) != 0;
  result.config.all_ns = (ctrl & kSauCtrlAllNs) != 0;
  result.config.sregion = static_cast<std::uint8_t>(type & 0xFFu);
  bool malformed = false;

  if ((ctrl & kSauCtrlReservedMask) != 0) {
    result.diagnostics.push_back(make_diagnostic(
        DiagnosticSeverity::Error, DiagnosticCode::SauCtrlReservedBits, 0, 0,
        "SAU_CTRL reserved bits [31:2] must be zero"));
    malformed = true;
  }
  if ((type & kSauTypeReservedMask) != 0) {
    result.diagnostics.push_back(make_diagnostic(
        DiagnosticSeverity::Error, DiagnosticCode::SauTypeReservedBits, 0, 0,
        "SAU_TYPE reserved bits [31:8] must be zero"));
    malformed = true;
  }

  std::array<bool, 256> seen{};

  for (const RawSauRegion& raw : registers) {
    bool region_malformed = false;
    if (raw.index >= result.config.sregion) {
      result.diagnostics.push_back(make_diagnostic(
          DiagnosticSeverity::Error,
          DiagnosticCode::SauRegionIndexOutOfRange, raw.index, 0,
          "SAU region index is outside SAU_TYPE.SREGION"));
      malformed = true;
      region_malformed = true;
    } else if (seen[raw.index]) {
      result.diagnostics.push_back(make_diagnostic(
          DiagnosticSeverity::Error,
          DiagnosticCode::DuplicateSauRegionIndex, raw.index, 0,
          "duplicate SAU region index"));
      malformed = true;
      region_malformed = true;
    } else {
      seen[raw.index] = true;
    }

    if ((raw.rbar & kSauRbarReservedMask) != 0) {
      result.diagnostics.push_back(make_diagnostic(
          DiagnosticSeverity::Error,
          DiagnosticCode::SauRbarReservedBits, raw.index, 0,
          "SAU_RBAR reserved bits [4:0] must be zero"));
      malformed = true;
      region_malformed = true;
    }
    if ((raw.rlar & kSauRlarReservedMask) != 0) {
      result.diagnostics.push_back(make_diagnostic(
          DiagnosticSeverity::Error,
          DiagnosticCode::SauRlarReservedBits, raw.index, 0,
          "SAU_RLAR reserved bits [4:2] must be zero"));
      malformed = true;
      region_malformed = true;
    }

    if ((raw.rlar & kSauRlarEnable) == 0 || region_malformed) {
      continue;
    }

    SauRegion region;
    region.index = static_cast<std::uint8_t>(raw.index);
    region.base = raw.rbar & kSauAddressMask;
    region.limit = (raw.rlar & kSauAddressMask) | kSauRbarReservedMask;
    region.nsc = (raw.rlar & kSauRlarNsc) != 0;

    if (region.base > region.limit) {
      result.diagnostics.push_back(make_diagnostic(
          DiagnosticSeverity::Error,
          DiagnosticCode::SauRegionLimitBeforeBase, raw.index, region.base,
          "SAU region base is greater than its inclusive limit"));
      malformed = true;
      continue;
    }
    result.config.regions.push_back(region);
  }

  std::sort(result.config.regions.begin(), result.config.regions.end(),
            [](const SauRegion& left, const SauRegion& right) {
              return left.index < right.index;
            });

  for (std::size_t left = 0; left < result.config.regions.size(); ++left) {
    for (std::size_t right = left + 1;
         right < result.config.regions.size(); ++right) {
      const SauRegion& first = result.config.regions[left];
      const SauRegion& second = result.config.regions[right];
      if (!overlaps(first.base, static_cast<std::uint64_t>(first.limit) + 1u,
                    second.base,
                    static_cast<std::uint64_t>(second.limit) + 1u)) {
        continue;
      }
      const std::uint32_t overlap_address =
          std::max(first.base, second.base);
      result.diagnostics.push_back(make_diagnostic(
          DiagnosticSeverity::Warning,
          DiagnosticCode::OverlappingSauRegions, first.index, overlap_address,
          "enabled SAU regions overlap; effective attribution is the highest "
          "security level"));
    }
  }

  result.accepted = !malformed;
  return result;
}

SauParseResult parse_sau_registers_le(const std::uint8_t* ctrl,
                                      const std::uint8_t* type,
                                      const std::uint8_t* regions,
                                      std::size_t region_slots) {
  if (ctrl == nullptr || type == nullptr ||
      (region_slots != 0 && regions == nullptr)) {
    SauParseResult result;
    result.diagnostics.push_back(make_diagnostic(
        DiagnosticSeverity::Error, DiagnosticCode::InvalidRegisterImage, 0, 0,
        "null pointer in little-endian SAU register image"));
    return result;
  }
  if (region_slots >
      (std::numeric_limits<std::size_t>::max() - 7u) / 8u) {
    SauParseResult result;
    result.diagnostics.push_back(make_diagnostic(
        DiagnosticSeverity::Error, DiagnosticCode::InvalidRegisterImage, 0, 0,
        "little-endian SAU register image is too large"));
    return result;
  }

  std::vector<RawSauRegion> raw_regions;
  raw_regions.reserve(region_slots);
  for (std::size_t index = 0; index < region_slots; ++index) {
    RawSauRegion raw;
    raw.index = static_cast<std::uint32_t>(index);
    raw.rbar = load_le32(regions + index * 8u);
    raw.rlar = load_le32(regions + index * 8u + 4u);
    raw_regions.push_back(raw);
  }
  return parse_sau_registers(load_le32(ctrl), load_le32(type), raw_regions);
}

SauParseResult parse_sau_registers_le(const std::uint8_t* ctrl,
                                      const std::uint8_t* type,
                                      const std::uint8_t* regions) {
  const std::size_t region_slots =
      type == nullptr ? 0u
                      : static_cast<std::size_t>(load_le32(type) & 0xFFu);
  return parse_sau_registers_le(ctrl, type, regions, region_slots);
}

SecurityModel::SecurityModel(SauConfig sau, IdauConfig idau, MpuConfig mpu)
    : sau_(std::move(sau)), idau_(std::move(idau)), mpu_(std::move(mpu)) {
  std::sort(sau_.regions.begin(), sau_.regions.end(),
            [](const SauRegion& left, const SauRegion& right) {
              return left.index < right.index;
            });
}

Attribution SecurityModel::attribute(std::uint32_t address) const noexcept {
  const SauLookup sau = lookup_sau(sau_, address);
  const IdauLookup idau = lookup_idau(idau_, address);

  Attribution result;
  result.sau_region = sau.region;
  result.sau_region_valid = sau.region_valid;
  result.idau_region = idau.region;
  result.idau_region_valid = idau.region_valid;

  const SecurityState idau_state = to_security_state(idau.state);
  if (idau_state == SecurityState::Exempt) {
    result.state = SecurityState::Exempt;
  } else if (security_rank(idau_state) > security_rank(sau.state)) {
    result.state = idau_state;
  } else {
    result.state = sau.state;
  }
  return result;
}

SecurityState SecurityModel::security_at(std::uint32_t address) const noexcept {
  return attribute(address).state;
}

BufferCheckResult SecurityModel::check_non_secure_buffer(
    std::uint32_t base, std::uint32_t size, Privilege privilege,
    BufferAccess access) const noexcept {
  BufferCheckResult result;
  if (size == 0) {
    result.ok = true;
    result.end_exclusive = base;
    return result;
  }

  const std::uint64_t end = static_cast<std::uint64_t>(base) + size;
  if (end > std::numeric_limits<std::uint32_t>::max()) {
    result.error = BufferCheckError::Overflow;
    result.failing_address = base;
    return result;
  }
  result.end_exclusive = static_cast<std::uint32_t>(end);

  std::vector<std::uint64_t> boundaries;
  boundaries.reserve(2 + sau_.regions.size() * 2 + idau_.regions.size() * 2 +
                     mpu_.regions.size() * 2);
  boundaries.push_back(base);
  boundaries.push_back(end);

  const auto add_clipped = [&](std::uint64_t begin, std::uint64_t region_end) {
    if (overlaps(begin, region_end, base, end)) {
      boundaries.push_back(std::max<std::uint64_t>(begin, base));
      boundaries.push_back(std::min<std::uint64_t>(region_end, end));
    }
  };

  if (sau_.enabled) {
    for (const SauRegion& region : sau_.regions) {
      add_clipped(region.base,
                  static_cast<std::uint64_t>(region.limit) + 1u);
    }
  }
  for (const IdauRegion& region : idau_.regions) {
    add_clipped(region.base, static_cast<std::uint64_t>(region.limit) + 1u);
  }
  for (const MpuRegion& region : mpu_.regions) {
    add_clipped(region.base,
                static_cast<std::uint64_t>(region.limit) + 1u);
  }

  std::sort(boundaries.begin(), boundaries.end());
  boundaries.erase(std::unique(boundaries.begin(), boundaries.end()),
                   boundaries.end());

  for (std::size_t index = 0; index + 1 < boundaries.size(); ++index) {
    const std::uint64_t begin = boundaries[index];
    const std::uint64_t segment_end = boundaries[index + 1];
    if (begin >= end || begin == segment_end) {
      break;
    }

    const auto address = static_cast<std::uint32_t>(begin);
    const SecurityState state = attribute(address).state;
    if (state == SecurityState::Exempt) {
      result.error = BufferCheckError::ExemptRegion;
      result.failing_address = address;
      result.failing_state = state;
      return result;
    }
    if (state != SecurityState::NS) {
      result.error = BufferCheckError::NotNonSecure;
      result.failing_address = address;
      result.failing_state = state;
      return result;
    }

    const MpuLookup mpu = lookup_mpu(mpu_, address, false, privilege);
    if ((access == BufferAccess::Read ||
         access == BufferAccess::ReadWrite) &&
        !mpu.permissions.read) {
      result.error = BufferCheckError::ReadDenied;
      result.failing_address = address;
      result.failing_state = state;
      return result;
    }
    if ((access == BufferAccess::Write ||
         access == BufferAccess::ReadWrite) &&
        !mpu.permissions.write) {
      result.error = BufferCheckError::WriteDenied;
      result.failing_address = address;
      result.failing_state = state;
      return result;
    }
  }

  result.ok = true;
  result.error = BufferCheckError::None;
  return result;
}

TtResult SecurityModel::test_target(std::uint32_t address, TtVariant variant,
                                    bool execute_in_secure_state) const noexcept {
  const Attribution attribution = attribute(address);

  const bool unprivileged =
      variant == TtVariant::TTT || variant == TtVariant::TTAT;
  const bool alternate_non_secure =
      variant == TtVariant::TTA || variant == TtVariant::TTAT;
  const Privilege privilege =
      unprivileged ? Privilege::Unprivileged : Privilege::Privileged;
  const bool selected_secure_view =
      !alternate_non_secure && execute_in_secure_state;

  const bool target_secure = is_secure_state(attribution.state);
  const bool target_non_secure =
      attribution.state == SecurityState::NS;
  const bool target_exempt =
      attribution.state == SecurityState::Exempt;

  TtResult result;
  result.S = target_secure;
  result.secure = target_secure;
  result.SREGION = attribution.sau_region;
  result.sau_region = attribution.sau_region;
  result.SRVALID = attribution.sau_region_valid;
  result.sau_region_valid = attribution.sau_region_valid;
  result.IRVALID = attribution.idau_region_valid;
  result.idau_region_valid = attribution.idau_region_valid;
  result.IREGION = attribution.idau_region;
  result.idau_region = attribution.idau_region;
  result.attribution = attribution.state;

  bool selected_read = false;
  bool selected_write = false;
  MpuLookup selected_mpu;

  if (target_exempt) {
    selected_read = true;
    selected_write = true;
  } else if (selected_secure_view) {
    selected_mpu = lookup_mpu(mpu_, address, target_secure, privilege);
    selected_read = selected_mpu.permissions.read;
    selected_write = selected_mpu.permissions.write;
  } else if (target_non_secure) {
    selected_mpu = lookup_mpu(mpu_, address, false, privilege);
    selected_read = selected_mpu.permissions.read;
    selected_write = selected_mpu.permissions.write;
  }

  result.read_ok = selected_read;
  result.readwrite_ok = selected_read && selected_write;
  result.MPUREGION = selected_mpu.region;
  result.MPURVALID = selected_mpu.region_valid;

  if (target_non_secure) {
    const MpuLookup non_secure_mpu =
        lookup_mpu(mpu_, address, false, privilege);
    result.NSR = non_secure_mpu.permissions.read;
    result.NSRW = non_secure_mpu.permissions.read &&
                  non_secure_mpu.permissions.write;
  }
  if (target_secure) {
    const MpuLookup secure_mpu =
        lookup_mpu(mpu_, address, true, privilege);
    result.SR = secure_mpu.permissions.read;
    result.SRW = secure_mpu.permissions.read &&
                 secure_mpu.permissions.write;
  }

  result.nonsecure_read_ok = result.NSR;
  result.nonsecure_readwrite_ok = result.NSRW;
  return result;
}

std::uint32_t TtResult::encode() const noexcept {
  std::uint32_t value = 0;
  value |= static_cast<std::uint32_t>(MPUREGION);
  value |= static_cast<std::uint32_t>(SREGION) << 8u;
  value |= static_cast<std::uint32_t>(MPURVALID) << 16u;
  value |= static_cast<std::uint32_t>(SRVALID) << 17u;
  value |= static_cast<std::uint32_t>(read_ok) << 18u;
  value |= static_cast<std::uint32_t>(readwrite_ok) << 19u;
  value |= static_cast<std::uint32_t>(NSR) << 20u;
  value |= static_cast<std::uint32_t>(NSRW) << 21u;
  value |= static_cast<std::uint32_t>(S) << 22u;
  value |= static_cast<std::uint32_t>(IRVALID) << 23u;
  value |= static_cast<std::uint32_t>(IREGION) << 24u;
  return value;
}

bool InstructionImage::contains(std::uint32_t address,
                                std::size_t length) const noexcept {
  if (length == 0) {
    return address >= base &&
           static_cast<std::uint64_t>(address) <=
               static_cast<std::uint64_t>(base) + bytes.size();
  }
  const std::uint64_t begin = address;
  const std::uint64_t image_begin = base;
  const std::uint64_t image_end =
      image_begin + static_cast<std::uint64_t>(bytes.size());
  return begin >= image_begin && begin <= image_end &&
         static_cast<std::uint64_t>(length) <= image_end - begin;
}

const std::uint8_t* InstructionImage::at(std::uint32_t address,
                                         std::size_t length) const noexcept {
  if (!contains(address, length)) {
    return nullptr;
  }
  const std::size_t offset =
      static_cast<std::size_t>(address - base);
  return bytes.data() + offset;
}

bool is_sg_halfword(std::uint16_t instruction) noexcept {
  return instruction == 0xE97Fu;
}

bool is_sg_at(const InstructionImage& image, std::uint32_t address) noexcept {
  const std::uint8_t* bytes = image.at(address, 2);
  if (bytes == nullptr) {
    return false;
  }
  const std::uint16_t halfword =
      static_cast<std::uint16_t>(bytes[0]) |
      static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[1]) << 8u);
  return is_sg_halfword(halfword);
}

NscAuditResult SecurityModel::audit_nsc(
    const InstructionImage& image,
    const std::vector<std::uint32_t>& public_entry_points) const {
  NscAuditResult result;

  const std::vector<std::uint64_t> attribution_edges =
      attribution_boundaries(sau_, idau_);
  std::set<std::uint32_t> mixed_slots;
  std::set<std::pair<std::uint32_t, std::uint32_t>> writable_reports;

  for (std::size_t edge = 0; edge + 1 < attribution_edges.size(); ++edge) {
    const std::uint64_t begin = attribution_edges[edge];
    const std::uint64_t end = attribution_edges[edge + 1];
    if (begin >= end || begin >= kAddressSpaceEnd) {
      continue;
    }
    const SecurityState state = attribute(static_cast<std::uint32_t>(begin)).state;
    if (state != SecurityState::NSC) {
      continue;
    }

    const auto check_slot = [&](std::uint32_t address) {
      const std::uint32_t slot = address & ~(kSauSlotSize - 1u);
      bool has_nsc = false;
      bool has_ns = false;
      for (std::uint32_t offset = 0; offset < kSauSlotSize; ++offset) {
        const SecurityState byte_state = security_at(slot + offset);
        has_nsc = has_nsc || byte_state == SecurityState::NSC;
        has_ns = has_ns || byte_state == SecurityState::NS;
      }
      if (has_nsc && has_ns && mixed_slots.insert(slot).second) {
        result.findings.push_back(make_diagnostic(
            DiagnosticSeverity::Error,
            DiagnosticCode::NscSlotMixesNsAndNsc, 0, slot,
            "32-byte attribution slot contains both NSC and NS bytes"));
      }
    };

    check_slot(static_cast<std::uint32_t>(begin));
    check_slot(static_cast<std::uint32_t>(end - 1u));

    if (!mpu_.enabled) {
      continue;
    }
    for (const MpuRegion& mpu_region : mpu_.regions) {
      const bool writable =
          mpu_region.privileged.write || mpu_region.unprivileged.write;
      if (!mpu_region.secure || !writable) {
        continue;
      }
      const std::uint64_t mpu_end =
          static_cast<std::uint64_t>(mpu_region.limit) + 1u;
      if (!overlaps(begin, end, mpu_region.base, mpu_end)) {
        continue;
      }
      const std::uint32_t overlap_address = static_cast<std::uint32_t>(
          std::max<std::uint64_t>(begin, mpu_region.base));
      if (writable_reports
              .insert({overlap_address, mpu_region.number})
              .second) {
        result.findings.push_back(make_diagnostic(
            DiagnosticSeverity::Error, DiagnosticCode::NscRegionWritable,
            mpu_region.number, overlap_address,
            "NSC memory overlaps a write-enabled Secure MPU region"));
      }
    }
  }

  for (const std::uint32_t entry : public_entry_points) {
    if ((entry & 0x3u) != 0) {
      result.findings.push_back(make_diagnostic(
          DiagnosticSeverity::Error, DiagnosticCode::NscEntryUnaligned, 0,
          entry, "NSC public entry point is not 4-byte aligned"));
    }
    if (attribute(entry).state != SecurityState::NSC) {
      result.findings.push_back(make_diagnostic(
          DiagnosticSeverity::Error, DiagnosticCode::NscEntryNotNsc, 0, entry,
          "public entry point is not attributed as NSC"));
      continue;
    }
    if (!image.contains(entry, 2)) {
      result.findings.push_back(make_diagnostic(
          DiagnosticSeverity::Error, DiagnosticCode::NscEntryOutsideImage, 0,
          entry, "public NSC entry point is outside the instruction image"));
      continue;
    }
    if (!is_sg_at(image, entry)) {
      result.findings.push_back(make_diagnostic(
          DiagnosticSeverity::Error, DiagnosticCode::NscEntryMissingSg, 0,
          entry, "public NSC entry point does not begin with an SG halfword"));
    }
  }

  result.ok = std::none_of(
      result.findings.begin(), result.findings.end(),
      [](const Diagnostic& finding) {
        return finding.severity == DiagnosticSeverity::Error;
      });
  return result;
}

}  // namespace armv8m
