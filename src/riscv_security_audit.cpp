#include "rvsec/riscv_security_audit.hpp"

#include <algorithm>
#include <limits>
#include <sstream>
#include <utility>

namespace rvsec {
namespace {

constexpr std::uint64_t kAddressLimit = (std::uint64_t{1} << 62);

bool has_finding(const std::vector<Finding>& findings, FindingCode code) {
  return std::any_of(findings.begin(), findings.end(),
                     [code](const Finding& finding) { return finding.code == code; });
}

Finding make_finding(FindingCode code, AuditLayer layer, Severity severity,
                     const PhysicalRange& range, std::string message) {
  Finding finding;
  finding.code = code;
  finding.layer = layer;
  finding.severity = severity;
  finding.range = range;
  finding.message = std::move(message);
  return finding;
}

bool shift_pmpaddr(std::uint64_t units, std::uint64_t& address, bool& end_at_limit) {
  if (units < kAddressLimit) {
    address = units << 2U;
    end_at_limit = false;
    return true;
  }
  if (units == kAddressLimit) {
    address = 0;
    end_at_limit = true;
    return true;
  }
  return false;
}

DecodedAddress failed_decode(MatchMode mode, DecodeFailure failure) {
  DecodedAddress decoded;
  decoded.mode = mode;
  decoded.failure = failure;
  return decoded;
}

std::pair<AccessPermissions, AccessPermissions> smepmp_locked_permissions(
    bool r, bool w, bool x) {
  AccessPermissions machine;
  AccessPermissions supervisor;
  const unsigned bits = (x ? 1U : 0U) | (w ? 2U : 0U) | (r ? 4U : 0U);
  switch (bits) {
    case 0U:
      break;
    case 1U:
      machine.execute = true;
      break;
    case 2U:
      machine.execute = true;
      supervisor.execute = true;
      break;
    case 3U:
      machine.read = true;
      machine.execute = true;
      supervisor.execute = true;
      break;
    case 4U:
      machine.read = true;
      break;
    case 5U:
      machine.read = true;
      machine.execute = true;
      break;
    case 6U:
      machine.read = true;
      machine.write = true;
      break;
    case 7U:
      machine.read = true;
      supervisor.read = true;
      break;
    default:
      break;
  }
  return {machine, supervisor};
}

std::pair<AccessPermissions, AccessPermissions> smepmp_unlocked_permissions(
    bool r, bool w, bool x) {
  AccessPermissions machine;
  AccessPermissions supervisor;
  const unsigned bits = (x ? 1U : 0U) | (w ? 2U : 0U) | (r ? 4U : 0U);
  switch (bits) {
    case 0U:
      break;
    case 1U:
      supervisor.execute = true;
      break;
    case 2U:
      machine.read = true;
      machine.write = true;
      supervisor.read = true;
      break;
    case 3U:
      machine.read = true;
      machine.write = true;
      supervisor.read = true;
      supervisor.write = true;
      break;
    case 4U:
      supervisor.read = true;
      break;
    case 5U:
      supervisor.read = true;
      supervisor.execute = true;
      break;
    case 6U:
      supervisor.read = true;
      supervisor.write = true;
      break;
    case 7U:
      supervisor.read = true;
      supervisor.write = true;
      supervisor.execute = true;
      break;
    default:
      break;
  }
  return {machine, supervisor};
}

std::pair<AccessPermissions, AccessPermissions> pmp_permissions(
  const PmpConfig& config, bool mml) {
  if (!mml) {
    const AccessPermissions perms =
        permissions(config.read, config.write, config.execute);
    return {perms, perms};
  }
  if (config.locked) {
    return smepmp_locked_permissions(config.read, config.write, config.execute);
  }
  return smepmp_unlocked_permissions(config.read, config.write, config.execute);
}

struct SpmpRulePermissions {
  AccessPermissions supervisor;
  AccessPermissions user;
};

SpmpRulePermissions spmp_permissions(const SpmpConfig& config, bool sum) {
  SpmpRulePermissions result;
  if (config.shared) {
    if (config.execute) {
      result.supervisor = permissions(true, false, true);
      result.user = permissions(config.read, false, true);
    } else {
      result.supervisor = permissions(true, true, false);
      result.user = permissions(true, config.write, false);
    }
    return result;
  }

  if (config.user) {
    result.user = permissions(config.read, config.write, config.execute);
    if (sum) {
      result.supervisor = permissions(config.read, config.write, false);
    }
    return result;
  }

  result.supervisor = permissions(config.read, config.write, config.execute);
  return result;
}

bool first_match(const PmpDecodeResult& decode, const PhysicalRange& range,
                 std::size_t& index) {
  for (std::size_t i = 0; i < decode.count; ++i) {
    const DecodedPmpEntry& entry = decode.entries[i];
    if (entry.enabled && entry.valid && entry.range.contains(range.begin)) {
      index = i;
      return true;
    }
  }
  return false;
}

bool first_match(const SpmpDecodeResult& decode, const PhysicalRange& range,
                 std::size_t& index) {
  for (std::size_t i = 0; i < decode.count; ++i) {
    const DecodedSpmpEntry& entry = decode.entries[i];
    if (entry.enabled && entry.valid && entry.range.contains(range.begin)) {
      index = i;
      return true;
    }
  }
  return false;
}

void resolve_permissions(const SystemSnapshot& snapshot,
                         const PmpDecodeResult& pmp_decode,
                         const SpmpDecodeResult& spmp_decode,
                         const PhysicalRange& range,
                         AtomicPermissions& output) {
  const bool mml = (snapshot.pmp.mseccfg & kMseccfgMml) != 0;
  const bool mmwp = (snapshot.pmp.mseccfg & kMseccfgMmwp) != 0;

  std::size_t pmp_index = kNoIndex;
  const bool pmp_matched = first_match(pmp_decode, range, pmp_index);
  AccessPermissions pmp_machine;
  AccessPermissions pmp_supervisor;
  if (pmp_matched) {
    const auto perms = pmp_permissions(pmp_decode.entries[pmp_index].config, mml);
    pmp_machine = perms.first;
    pmp_supervisor = perms.second;
    output.pmp_supervisor_index = pmp_index;
  } else {
    pmp_supervisor = no_permissions();
  }

  if (!mml && !mmwp) {
    output.machine = all_permissions();
    output.pmp_machine_index = kNoIndex;
  } else if (pmp_matched) {
    output.machine = pmp_machine;
    output.pmp_machine_index = pmp_index;
  } else {
    output.machine = mmwp ? no_permissions() : all_permissions();
    output.pmp_machine_index = kNoIndex;
  }

  output.supervisor = pmp_supervisor;
  output.user = pmp_supervisor;

  std::size_t spmp_index = kNoIndex;
  if (first_match(spmp_decode, range, spmp_index)) {
    const SpmpRulePermissions rule =
        spmp_permissions(spmp_decode.entries[spmp_index].config,
                         snapshot.spmp.sstatus_sum);
    output.supervisor.read = output.supervisor.read && rule.supervisor.read;
    output.supervisor.write = output.supervisor.write && rule.supervisor.write;
    output.supervisor.execute = output.supervisor.execute && rule.supervisor.execute;
    output.user.read = output.user.read && rule.user.read;
    output.user.write = output.user.write && rule.user.write;
    output.user.execute = output.user.execute && rule.user.execute;
    output.spmp_index = spmp_index;
  }
}

struct WorldGuardPermissions {
  WidMask read = 0;
  WidMask write = 0;
  WidMask execute = 0;
};

WorldGuardPermissions worldguard_permissions(const WorldGuardSnapshot& snapshot,
                                             const PhysicalRange& range) {
  for (std::size_t i = 0; i < snapshot.count && i < kMaxWorldGuardEntries; ++i) {
    const WorldGuardEntry& entry = snapshot.entries[i];
    if (!entry.range.empty() && entry.range.contains(range.begin)) {
      return WorldGuardPermissions{entry.read_wids, entry.write_wids,
                                   entry.execute_wids};
    }
  }
  return WorldGuardPermissions{snapshot.default_read_wids,
                               snapshot.default_write_wids,
                               snapshot.default_execute_wids};
}

bool is_protected_kind(ContractKind kind) {
  return kind == ContractKind::MONITOR_FIRMWARE || kind == ContractKind::TEE_PRIVATE;
}

bool is_security_contract_kind(ContractKind kind) {
  return kind != ContractKind::USER_MEMORY;
}

bool overlaps_any_contract(const std::vector<SecurityRegion>& regions,
                           const PhysicalRange& range) {
  return std::any_of(regions.begin(), regions.end(), [&range](const SecurityRegion& region) {
    return is_security_contract_kind(region.kind) && region.range.overlaps(range);
  });
}

bool permissions_broader(const AccessPermissions& candidate,
                         const AccessPermissions& protected_permissions) {
  return (candidate.read && !protected_permissions.read) ||
         (candidate.write && !protected_permissions.write) ||
         (candidate.execute && !protected_permissions.execute);
}

bool spmp_entry_is_protective(const DecodedSpmpEntry& entry, bool sum) {
  if (!entry.enabled || !entry.valid) {
    return false;
  }
  const SpmpRulePermissions rule = spmp_permissions(entry.config, sum);
  return entry.config.locked || !rule.user.write || !rule.supervisor.write;
}

bool pmp_entry_is_protective(const DecodedPmpEntry& entry, bool mml) {
  if (!entry.enabled || !entry.valid) {
    return false;
  }
  const auto rule = pmp_permissions(entry.config, mml);
  return entry.config.locked || !rule.second.write;
}

void audit_shadowing(const PmpDecodeResult& decode,
                     const SpmpDecodeResult& spmp_decode,
                     const SecurityContract& contract, bool mml, bool sum,
                     std::vector<Finding>& findings) {
  for (std::size_t high = 0; high < decode.count; ++high) {
    const DecodedPmpEntry& protected_entry = decode.entries[high];
    if (!pmp_entry_is_protective(protected_entry, mml) ||
        !overlaps_any_contract(contract.regions, protected_entry.range)) {
      continue;
    }
    const auto protected_permissions =
        pmp_permissions(protected_entry.config, mml);
    for (std::size_t low = 0; low < high; ++low) {
      const DecodedPmpEntry& shadowing_entry = decode.entries[low];
      if (!shadowing_entry.enabled || !shadowing_entry.valid ||
          !shadowing_entry.range.overlaps(protected_entry.range)) {
        continue;
      }
      const PhysicalRange overlap =
          shadowing_entry.range.intersection(protected_entry.range);
      if (!overlaps_any_contract(contract.regions, overlap)) {
        continue;
      }
      const auto low_permissions = pmp_permissions(shadowing_entry.config, mml);
      if (!permissions_broader(low_permissions.first, protected_permissions.first) &&
          !permissions_broader(low_permissions.second, protected_permissions.second)) {
        continue;
      }
      Finding finding = make_finding(
          FindingCode::SHADOWED_PROTECTION_ENTRY, AuditLayer::PMP, Severity::ERROR,
          overlap, "higher-index PMP protection is masked by a lower-index entry");
      finding.entry_index = high;
      finding.shadowing_entry_index = low;
      finding.permissions = low_permissions.second;
      findings.push_back(std::move(finding));
    }
  }

  for (std::size_t high = 0; high < spmp_decode.count; ++high) {
    const DecodedSpmpEntry& protected_entry = spmp_decode.entries[high];
    if (!spmp_entry_is_protective(protected_entry, sum) ||
        !overlaps_any_contract(contract.regions, protected_entry.range)) {
      continue;
    }
    const SpmpRulePermissions protected_permissions =
        spmp_permissions(protected_entry.config, sum);
    for (std::size_t low = 0; low < high; ++low) {
      const DecodedSpmpEntry& shadowing_entry = spmp_decode.entries[low];
      if (!shadowing_entry.enabled || !shadowing_entry.valid ||
          !shadowing_entry.range.overlaps(protected_entry.range)) {
        continue;
      }
      const PhysicalRange overlap =
          shadowing_entry.range.intersection(protected_entry.range);
      if (!overlaps_any_contract(contract.regions, overlap)) {
        continue;
      }
      const SpmpRulePermissions low_permissions =
          spmp_permissions(shadowing_entry.config, sum);
      if (!permissions_broader(low_permissions.supervisor,
                               protected_permissions.supervisor) &&
          !permissions_broader(low_permissions.user,
                               protected_permissions.user)) {
        continue;
      }
      Finding finding = make_finding(
          FindingCode::SHADOWED_PROTECTION_ENTRY, AuditLayer::SPMP, Severity::ERROR,
          overlap, "higher-index sPMP protection is masked by a lower-index entry");
      finding.entry_index = high;
      finding.shadowing_entry_index = low;
      finding.permissions = low_permissions.supervisor;
      findings.push_back(std::move(finding));
    }
  }
}

std::uint64_t effective_authorized_wids(const SecurityRegion& region,
                                        const SecurityContract& contract) {
  if (region.authorized_wids_explicit) {
    return region.authorized_wids;
  }
  if (region.kind == ContractKind::TEE_PRIVATE) {
    return wid_mask(contract.tee_wid);
  }
  if (region.kind == ContractKind::MONITOR_FIRMWARE) {
    return wid_mask(contract.monitor_wid);
  }
  return std::numeric_limits<WidMask>::max();
}

std::vector<std::uint64_t> collect_breakpoints(
    const SystemSnapshot& snapshot, const PmpDecodeResult& pmp_decode,
    const SpmpDecodeResult& spmp_decode, const SecurityContract& contract) {
  std::vector<std::uint64_t> points;
  points.reserve(2U * (pmp_decode.count + spmp_decode.count +
                      snapshot.worldguard.count + contract.regions.size()) +
                 1U);
  points.push_back(0);

  const auto add_range = [&points](const PhysicalRange& range) {
    if (range.empty()) {
      return;
    }
    points.push_back(range.begin);
    if (!range.end_at_2_64) {
      points.push_back(range.end);
    }
  };

  for (std::size_t i = 0; i < pmp_decode.count; ++i) {
    if (pmp_decode.entries[i].enabled && pmp_decode.entries[i].valid) {
      add_range(pmp_decode.entries[i].range);
    }
  }
  for (std::size_t i = 0; i < spmp_decode.count; ++i) {
    if (spmp_decode.entries[i].enabled && spmp_decode.entries[i].valid) {
      add_range(spmp_decode.entries[i].range);
    }
  }
  for (std::size_t i = 0;
       i < snapshot.worldguard.count && i < kMaxWorldGuardEntries; ++i) {
    add_range(snapshot.worldguard.entries[i].range);
  }
  for (const SecurityRegion& region : contract.regions) {
    add_range(region.range);
  }

  std::sort(points.begin(), points.end());
  points.erase(std::unique(points.begin(), points.end()), points.end());
  return points;
}

std::vector<AtomicRegion> build_atomic_regions(
    const SystemSnapshot& snapshot, const PmpDecodeResult& pmp_decode,
    const SpmpDecodeResult& spmp_decode, const SecurityContract& contract) {
  const std::vector<std::uint64_t> points =
      collect_breakpoints(snapshot, pmp_decode, spmp_decode, contract);
  std::vector<AtomicRegion> atoms;
  if (points.empty()) {
    return atoms;
  }
  atoms.reserve(points.size());
  for (std::size_t i = 0; i < points.size(); ++i) {
    AtomicRegion atom;
    atom.range.begin = points[i];
    if (i + 1U < points.size()) {
      atom.range.end = points[i + 1U];
    } else {
      atom.range.end = 0;
      atom.range.end_at_2_64 = true;
    }
    if (!atom.range.end_at_2_64 && atom.range.end <= atom.range.begin) {
      continue;
    }
    resolve_permissions(snapshot, pmp_decode, spmp_decode, atom.range,
                        atom.permissions);
    atoms.push_back(std::move(atom));
  }
  return atoms;
}

void append_unique_findings(std::vector<Finding>& destination,
                            const std::vector<Finding>& source) {
  destination.insert(destination.end(), source.begin(), source.end());
}

bool has_error(const std::vector<Finding>& findings) {
  return std::any_of(findings.begin(), findings.end(), [](const Finding& finding) {
    return finding.severity == Severity::ERROR;
  });
}

}  // namespace

PmpConfig parse_pmp_config(std::uint8_t cfg) {
  PmpConfig config;
  config.read = (cfg & static_cast<std::uint8_t>(kPmpRead)) != 0;
  config.write = (cfg & static_cast<std::uint8_t>(kPmpWrite)) != 0;
  config.execute = (cfg & static_cast<std::uint8_t>(kPmpExecute)) != 0;
  config.locked = (cfg & static_cast<std::uint8_t>(kPmpLock)) != 0;
  const auto raw_mode = static_cast<std::uint8_t>(
      (cfg & static_cast<std::uint8_t>(kPmpAddressMask)) >> 3U);
  config.mode = static_cast<MatchMode>(raw_mode);
  return config;
}

SpmpConfig parse_spmp_config(std::uint16_t cfg) {
  SpmpConfig config;
  config.read = (cfg & static_cast<std::uint16_t>(kSpmpRead)) != 0;
  config.write = (cfg & static_cast<std::uint16_t>(kSpmpWrite)) != 0;
  config.execute = (cfg & static_cast<std::uint16_t>(kSpmpExecute)) != 0;
  config.locked = (cfg & static_cast<std::uint16_t>(kSpmpLock)) != 0;
  config.user = (cfg & static_cast<std::uint16_t>(kSpmpU)) != 0;
  config.shared =
      (cfg & static_cast<std::uint16_t>(kSpmpShared | kSpmpLegacyShared)) != 0;
  const auto raw_mode =
      static_cast<std::uint8_t>((cfg & kSpmpAddressMask) >> 3U);
  config.mode = static_cast<MatchMode>(raw_mode);
  return config;
}

DecodedAddress decode_address(MatchMode mode, std::uint64_t address,
                              std::uint64_t previous_address, bool first_entry) {
  DecodedAddress decoded;
  decoded.mode = mode;
  if (mode == MatchMode::OFF) {
    return decoded;
  }

  if (mode == MatchMode::TOR) {
    if (address <= previous_address) {
      return failed_decode(mode, DecodeFailure::TOR_REVERSED);
    }
    std::uint64_t lower = 0;
    bool lower_at_limit = false;
    if (!first_entry) {
      if (!shift_pmpaddr(previous_address, lower, lower_at_limit) ||
          lower_at_limit) {
        return failed_decode(mode, DecodeFailure::ADDRESS_OVERFLOW);
      }
    }
    std::uint64_t upper = 0;
    bool upper_at_limit = false;
    if (!shift_pmpaddr(address, upper, upper_at_limit)) {
      return failed_decode(mode, DecodeFailure::ADDRESS_OVERFLOW);
    }
    if (!upper_at_limit && upper <= lower) {
      return failed_decode(mode, DecodeFailure::TOR_REVERSED);
    }
    decoded.range.begin = lower;
    decoded.range.end = upper_at_limit ? 0 : upper;
    decoded.range.end_at_2_64 = upper_at_limit;
    return decoded;
  }

  if (mode == MatchMode::NA4) {
    if (address > (UINT64_MAX >> 2U)) {
      return failed_decode(mode, DecodeFailure::ADDRESS_OVERFLOW);
    }
    const std::uint64_t base = address << 2U;
    decoded.range.begin = base;
    if (base == UINT64_MAX - 3U) {
      decoded.range.end = 0;
      decoded.range.end_at_2_64 = true;
    } else {
      decoded.range.end = base + 4U;
      decoded.range.end_at_2_64 = false;
    }
    return decoded;
  }

  if (address == UINT64_MAX) {
    decoded.range = PhysicalRange::full();
    return decoded;
  }

  unsigned lowest_zero = 0;
  std::uint64_t inverted = ~address;
  while ((inverted & 1U) == 0U) {
    ++lowest_zero;
    inverted >>= 1U;
  }

  if (lowest_zero >= 62U) {
    return failed_decode(mode, DecodeFailure::ADDRESS_OVERFLOW);
  }

  if (lowest_zero == 61U) {
    const std::uint64_t units_mask =
        (std::uint64_t{1} << (lowest_zero + 1U)) - 1U;
    if ((address & ~units_mask) != 0) {
      return failed_decode(mode, DecodeFailure::ADDRESS_OVERFLOW);
    }
    decoded.range = PhysicalRange::full();
    return decoded;
  }

  const std::uint64_t units_mask =
      (std::uint64_t{1} << (lowest_zero + 1U)) - 1U;
  const std::uint64_t units = address & ~units_mask;
  if (units > (UINT64_MAX >> 2U)) {
    return failed_decode(mode, DecodeFailure::ADDRESS_OVERFLOW);
  }
  const std::uint64_t base = units << 2U;
  const std::uint64_t size = std::uint64_t{1} << (lowest_zero + 3U);
  decoded.range.begin = base;
  if (base == (std::uint64_t{0} - size)) {
    decoded.range.end = 0;
    decoded.range.end_at_2_64 = true;
  } else if (base > UINT64_MAX - size) {
    return failed_decode(mode, DecodeFailure::ADDRESS_OVERFLOW);
  } else {
    decoded.range.end = base + size;
    decoded.range.end_at_2_64 = false;
  }
  return decoded;
}

bool PmpDecodeResult::ok() const {
  return !has_error(findings);
}

bool SpmpDecodeResult::ok() const {
  return !has_error(findings);
}

PmpDecodeResult decode_pmp(const PmpSnapshot& snapshot) {
  PmpDecodeResult result;
  result.count = std::min(snapshot.count, kMaxPmpEntries);
  const bool mml = (snapshot.mseccfg & kMseccfgMml) != 0;

  for (std::size_t i = 0; i < result.count; ++i) {
    DecodedPmpEntry& output = result.entries[i];
    output.index = i;
    output.cfg = snapshot.entries[i].cfg;
    output.addr = snapshot.entries[i].addr;
    output.config = parse_pmp_config(output.cfg);

    if (!mml && output.config.write && !output.config.read) {
      output.valid = false;
      Finding finding = make_finding(
          FindingCode::INVALID_PMP_ENCODING, AuditLayer::PMP, Severity::ERROR,
          PhysicalRange{}, "PMP R=0/W=1 is reserved when Smepmp.MML is clear");
      finding.entry_index = i;
      result.findings.push_back(std::move(finding));
      continue;
    }

    const std::uint64_t previous = i == 0U ? 0U : snapshot.entries[i - 1U].addr;
    const DecodedAddress decoded =
        decode_address(output.config.mode, output.addr, previous, i == 0U);
    if (!decoded.valid()) {
      output.valid = false;
      const FindingCode code = decoded.failure == DecodeFailure::TOR_REVERSED
                                   ? FindingCode::INVALID_TOR_RANGE
                                   : FindingCode::ADDRESS_OVERFLOW;
      Finding finding = make_finding(
          code, AuditLayer::PMP, Severity::ERROR, PhysicalRange{},
          code == FindingCode::INVALID_TOR_RANGE
              ? "PMP TOR range is reversed or zero length"
              : "PMP address does not fit in the 64-bit physical address space");
      finding.entry_index = i;
      result.findings.push_back(std::move(finding));
      continue;
    }

    output.range = decoded.range;
    output.enabled = decoded.active();
  }
  return result;
}

SpmpDecodeResult decode_spmp(const SpmpSnapshot& snapshot) {
  SpmpDecodeResult result;
  result.count = std::min(snapshot.count, kMaxSpmpEntries);

  for (std::size_t i = 0; i < result.count; ++i) {
    DecodedSpmpEntry& output = result.entries[i];
    output.index = i;
    output.cfg = snapshot.entries[i].cfg;
    output.addr = snapshot.entries[i].addr;
    output.config = parse_spmp_config(output.cfg);

    if (output.config.mode != MatchMode::OFF && output.config.write &&
        !output.config.read) {
      output.valid = false;
      Finding finding = make_finding(
          FindingCode::INVALID_SPMP_ENCODING, AuditLayer::SPMP, Severity::ERROR,
          PhysicalRange{}, "sPMP R=0/W=1 is a reserved write-only encoding");
      finding.entry_index = i;
      result.findings.push_back(std::move(finding));
      continue;
    }

    const std::uint64_t previous = i == 0U ? 0U : snapshot.entries[i - 1U].addr;
    const DecodedAddress decoded =
        decode_address(output.config.mode, output.addr, previous, i == 0U);
    if (!decoded.valid()) {
      output.valid = false;
      const FindingCode code = decoded.failure == DecodeFailure::TOR_REVERSED
                                   ? FindingCode::INVALID_TOR_RANGE
                                   : FindingCode::ADDRESS_OVERFLOW;
      Finding finding = make_finding(
          code, AuditLayer::SPMP, Severity::ERROR, PhysicalRange{},
          code == FindingCode::INVALID_TOR_RANGE
              ? "sPMP TOR range is reversed or zero length"
              : "sPMP address does not fit in the 64-bit physical address space");
      finding.entry_index = i;
      result.findings.push_back(std::move(finding));
      continue;
    }

    output.range = decoded.range;
    const bool switched =
        i < 64U && ((snapshot.spmpswitch >> i) & std::uint64_t{1}) != 0;
    output.enabled = decoded.active() && switched;
  }
  return result;
}

bool AuditReport::ok() const {
  return !has_error(findings);
}

bool AuditReport::has(FindingCode code) const {
  return has_finding(findings, code);
}

std::size_t AuditReport::count(FindingCode code) const {
  return static_cast<std::size_t>(std::count_if(
      findings.begin(), findings.end(),
      [code](const Finding& finding) { return finding.code == code; }));
}

AuditReport audit_system(const SystemSnapshot& snapshot,
                         const SecurityContract& contract) {
  AuditReport report;
  report.pmp_decode = decode_pmp(snapshot.pmp);
  report.spmp_decode = decode_spmp(snapshot.spmp);
  append_unique_findings(report.findings, report.pmp_decode.findings);
  append_unique_findings(report.findings, report.spmp_decode.findings);

  const bool mml = (snapshot.pmp.mseccfg & kMseccfgMml) != 0;
  const bool mmwp = (snapshot.pmp.mseccfg & kMseccfgMmwp) != 0;
  const bool rlb = (snapshot.pmp.mseccfg & kMseccfgRlb) != 0;
  if (contract.require_rlb_clear && rlb) {
    report.findings.push_back(make_finding(
        FindingCode::RLB_SET, AuditLayer::SYSTEM, Severity::ERROR,
        PhysicalRange::full(),
        "mseccfg.RLB remains set; locked PMP entries can be modified"));
  }
  if (contract.require_mmwp && !mmwp) {
    report.findings.push_back(make_finding(
        FindingCode::MMWP_DISABLED, AuditLayer::SYSTEM, Severity::ERROR,
        PhysicalRange::full(),
        "mseccfg.MMWP is clear; M-mode no-match accesses default-allow"));
  }

  for (std::size_t i = 0;
       i < snapshot.worldguard.count && i < kMaxWorldGuardEntries; ++i) {
    if (snapshot.worldguard.entries[i].range.empty()) {
      Finding finding = make_finding(
          FindingCode::INVALID_WORLDGUARD_RANGE, AuditLayer::WORLDGUARD,
          Severity::ERROR, snapshot.worldguard.entries[i].range,
          "WorldGuard entry has an empty or reversed physical range");
      finding.entry_index = i;
      report.findings.push_back(std::move(finding));
    }
  }

  for (std::size_t i = 0; i < contract.regions.size(); ++i) {
    if (contract.regions[i].range.empty()) {
      Finding finding = make_finding(
          FindingCode::INVALID_CONTRACT_RANGE, AuditLayer::CONTRACT,
          Severity::ERROR, contract.regions[i].range,
          "security contract region has an empty or reversed physical range");
      finding.entry_index = i;
      report.findings.push_back(std::move(finding));
    }
  }

  report.atomic_regions =
      build_atomic_regions(snapshot, report.pmp_decode, report.spmp_decode, contract);

  for (const AtomicRegion& atom : report.atomic_regions) {
    for (const SecurityRegion& region : contract.regions) {
      if (!is_protected_kind(region.kind) || !region.range.overlaps(atom.range)) {
        continue;
      }
      const PhysicalRange overlap = region.range.intersection(atom.range);

      if (contract.require_secure_firmware_locked &&
          region.kind == ContractKind::MONITOR_FIRMWARE) {
        bool locked_coverage = false;
        for (std::size_t i = 0; i < report.pmp_decode.count; ++i) {
          const DecodedPmpEntry& entry = report.pmp_decode.entries[i];
          if (entry.enabled && entry.valid && entry.config.locked &&
              entry.range.contains(overlap)) {
            locked_coverage = true;
            break;
          }
        }
        if (!locked_coverage) {
          Finding finding = make_finding(
              FindingCode::SECURE_FIRMWARE_ENTRY_NOT_LOCKED, AuditLayer::PMP,
              Severity::ERROR, overlap,
              "secure monitor firmware is not fully covered by a locked PMP entry");
          finding.range = overlap;
          report.findings.push_back(std::move(finding));
        }
      }

      const AccessPermissions lower_mode =
          atom.permissions.supervisor.read || atom.permissions.supervisor.write ||
                  atom.permissions.supervisor.execute
              ? atom.permissions.supervisor
              : AccessPermissions{};
      const AccessPermissions user_mode = atom.permissions.user;
      if (lower_mode.any() || user_mode.any()) {
        Finding finding = make_finding(
            FindingCode::CONFIDENTIAL_REGION_EXPOSED, AuditLayer::CONTRACT,
            Severity::ERROR, overlap,
            "S-mode or U-mode has access to a protected monitor/TEE region");
        finding.permissions = permissions(
            lower_mode.read || user_mode.read, lower_mode.write || user_mode.write,
            lower_mode.execute || user_mode.execute);
        report.findings.push_back(std::move(finding));
      }

      if (contract.check_wid_isolation) {
        const WorldGuardPermissions wid =
            worldguard_permissions(snapshot.worldguard, atom.range);
        const WidMask authorized = effective_authorized_wids(region, contract);
        const WidMask unauthorized_read = wid.read & ~authorized;
        const WidMask unauthorized_write = wid.write & ~authorized;
        const WidMask unauthorized_execute = wid.execute & ~authorized;
        const WidMask unauthorized =
            unauthorized_read | unauthorized_write | unauthorized_execute;
        if (unauthorized != 0) {
          Finding finding = make_finding(
              FindingCode::UNAUTHORIZED_WID_ACCESS, AuditLayer::WORLDGUARD,
              Severity::ERROR, overlap,
              "an unauthorized WorldGuard WID has access to a private region");
          finding.wid_mask = unauthorized;
          finding.permissions =
              permissions(unauthorized_read != 0, unauthorized_write != 0,
                          unauthorized_execute != 0);
          report.findings.push_back(std::move(finding));
        }
      }
    }

    if (contract.require_wx) {
      const std::array<std::pair<const char*, AccessPermissions>, 3> modes{{
          {"M-mode", atom.permissions.machine},
          {"S-mode", atom.permissions.supervisor},
          {"U-mode", atom.permissions.user},
      }};
      for (const auto& mode : modes) {
        if (mode.second.write && mode.second.execute) {
          Finding finding = make_finding(
              FindingCode::WX_VIOLATION, AuditLayer::SYSTEM, Severity::ERROR,
              atom.range, std::string(mode.first) + " permissions are W+X");
          finding.permissions = mode.second;
          report.findings.push_back(std::move(finding));
        }
      }
    }

    if (mml && atom.permissions.machine.execute &&
        (atom.permissions.supervisor.write || atom.permissions.user.write)) {
      Finding finding = make_finding(
          FindingCode::M_EXECUTES_SU_WRITABLE, AuditLayer::SYSTEM,
          Severity::ERROR, atom.range,
          "MML=1 M-mode executes a region writable at S-mode or U-mode");
      finding.permissions = atom.permissions.machine;
      report.findings.push_back(std::move(finding));
    }
  }

  audit_shadowing(report.pmp_decode, report.spmp_decode, contract, mml,
                  snapshot.spmp.sstatus_sum, report.findings);
  return report;
}

Auditor::Auditor(SecurityContract contract) : contract_(std::move(contract)) {}

AuditReport Auditor::audit(const SystemSnapshot& snapshot) const {
  return audit_system(snapshot, contract_);
}

const char* to_string(FindingCode code) {
  switch (code) {
    case FindingCode::OK:
      return "OK";
    case FindingCode::INVALID_PMP_ENCODING:
      return "INVALID_PMP_ENCODING";
    case FindingCode::INVALID_SPMP_ENCODING:
      return "INVALID_SPMP_ENCODING";
    case FindingCode::INVALID_TOR_RANGE:
      return "INVALID_TOR_RANGE";
    case FindingCode::ADDRESS_OVERFLOW:
      return "ADDRESS_OVERFLOW";
    case FindingCode::RLB_SET:
      return "RLB_SET";
    case FindingCode::MMWP_DISABLED:
      return "MMWP_DISABLED";
    case FindingCode::SECURE_FIRMWARE_ENTRY_NOT_LOCKED:
      return "SECURE_FIRMWARE_ENTRY_NOT_LOCKED";
    case FindingCode::SHADOWED_PROTECTION_ENTRY:
      return "SHADOWED_PROTECTION_ENTRY";
    case FindingCode::UNAUTHORIZED_WID_ACCESS:
      return "UNAUTHORIZED_WID_ACCESS";
    case FindingCode::CONFIDENTIAL_REGION_EXPOSED:
      return "CONFIDENTIAL_REGION_EXPOSED";
    case FindingCode::WX_VIOLATION:
      return "WX_VIOLATION";
    case FindingCode::M_EXECUTES_SU_WRITABLE:
      return "M_EXECUTES_SU_WRITABLE";
    case FindingCode::INVALID_WORLDGUARD_RANGE:
      return "INVALID_WORLDGUARD_RANGE";
    case FindingCode::INVALID_CONTRACT_RANGE:
      return "INVALID_CONTRACT_RANGE";
  }
  return "UNKNOWN";
}

const char* to_string(MatchMode mode) {
  switch (mode) {
    case MatchMode::OFF:
      return "OFF";
    case MatchMode::TOR:
      return "TOR";
    case MatchMode::NA4:
      return "NA4";
    case MatchMode::NAPOT:
      return "NAPOT";
  }
  return "UNKNOWN";
}

const char* to_string(ContractKind kind) {
  switch (kind) {
    case ContractKind::MONITOR_FIRMWARE:
      return "MONITOR_FIRMWARE";
    case ContractKind::TEE_PRIVATE:
      return "TEE_PRIVATE";
    case ContractKind::SUPERVISOR_CODE:
      return "SUPERVISOR_CODE";
    case ContractKind::SUPERVISOR_DATA:
      return "SUPERVISOR_DATA";
    case ContractKind::USER_MEMORY:
      return "USER_MEMORY";
  }
  return "UNKNOWN";
}

}  // namespace rvsec
