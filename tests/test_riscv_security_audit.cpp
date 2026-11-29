#include "rvsec/riscv_security_audit.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace rvsec;

int g_failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
  if (!condition) {
    std::cerr << file << ':' << line << ": check failed: " << expression << '\n';
    ++g_failures;
  }
}

void check_u64(std::uint64_t actual, std::uint64_t expected, const char* expression,
               const char* file, int line) {
  if (actual != expected) {
    std::cerr << file << ':' << line << ": " << expression << " expected 0x"
              << std::hex << expected << " got 0x" << actual << std::dec << '\n';
    ++g_failures;
  }
}

#define CHECK(expr) check((expr), #expr, __FILE__, __LINE__)
#define CHECK_U64(actual, expected) \
  check_u64((actual), (expected), #actual, __FILE__, __LINE__)

std::uint8_t pmp_cfg(bool locked, bool read, bool write, bool execute,
                     MatchMode mode) {
  return static_cast<std::uint8_t>(
      (locked ? kPmpLock : 0U) | (read ? kPmpRead : 0U) |
      (write ? kPmpWrite : 0U) | (execute ? kPmpExecute : 0U) |
      (static_cast<std::uint64_t>(mode) << 3U));
}

std::uint16_t spmp_cfg(bool locked, bool read, bool write, bool execute,
                       bool user, bool shared, MatchMode mode) {
  return static_cast<std::uint16_t>(
      (locked ? kSpmpLock : 0U) | (read ? kSpmpRead : 0U) |
      (write ? kSpmpWrite : 0U) | (execute ? kSpmpExecute : 0U) |
      (user ? kSpmpU : 0U) | (shared ? kSpmpShared : 0U) |
      (static_cast<std::uint64_t>(mode) << 3U));
}

std::uint64_t napot_addr(std::uint64_t base, std::uint64_t size) {
  unsigned exponent = 0;
  std::uint64_t value = 1;
  while (value < size) {
    value <<= 1U;
    ++exponent;
  }
  const unsigned k = exponent - 3U;
  const std::uint64_t mask = (std::uint64_t{1} << k) - 1U;
  return (base >> 2U) | mask;
}

SystemSnapshot make_valid_system() {
  SystemSnapshot snapshot;
  snapshot.pmp.mseccfg = kMseccfgMml | kMseccfgMmwp;

  snapshot.pmp.count = 6;
  snapshot.pmp.entries[0] =
      PmpEntry{pmp_cfg(true, true, false, true, MatchMode::NAPOT),
               napot_addr(0x80000000U, 0x8000U)};
  snapshot.pmp.entries[1] =
      PmpEntry{pmp_cfg(true, true, true, false, MatchMode::NAPOT),
               napot_addr(0x80008000U, 0x8000U)};
  snapshot.pmp.entries[2] =
      PmpEntry{pmp_cfg(true, true, true, false, MatchMode::NAPOT),
               napot_addr(0x90000000U, 0x10000U)};
  snapshot.pmp.entries[3] =
      PmpEntry{pmp_cfg(false, true, false, true, MatchMode::NAPOT),
               napot_addr(0x80200000U, 0x10000U)};
  snapshot.pmp.entries[4] =
      PmpEntry{pmp_cfg(false, true, true, false, MatchMode::NAPOT),
               napot_addr(0x80210000U, 0x10000U)};
  snapshot.pmp.entries[5] =
      PmpEntry{pmp_cfg(false, true, true, false, MatchMode::NAPOT),
               napot_addr(0x80300000U, 0x100000U)};

  snapshot.spmp.count = 3;
  snapshot.spmp.spmpswitch = 0x7U;
  snapshot.spmp.entries[0] =
      SpmpEntry{spmp_cfg(true, true, false, true, false, false, MatchMode::NAPOT),
                napot_addr(0x80200000U, 0x10000U)};
  snapshot.spmp.entries[1] =
      SpmpEntry{spmp_cfg(true, true, true, false, false, false, MatchMode::NAPOT),
                napot_addr(0x80210000U, 0x10000U)};
  snapshot.spmp.entries[2] =
      SpmpEntry{spmp_cfg(true, true, true, false, true, false, MatchMode::NAPOT),
                napot_addr(0x80300000U, 0x100000U)};

  snapshot.worldguard.count = 2;
  snapshot.worldguard.entries[0].range =
      PhysicalRange::make(0x90000000U, 0x90010000U);
  snapshot.worldguard.entries[0].read_wids = wid_mask(1);
  snapshot.worldguard.entries[0].write_wids = wid_mask(1);
  snapshot.worldguard.entries[1].range =
      PhysicalRange::make(0x80000000U, 0x80010000U);
  snapshot.worldguard.entries[1].read_wids = wid_mask(0);
  snapshot.worldguard.entries[1].write_wids = wid_mask(0);
  return snapshot;
}

SecurityContract make_contract() {
  SecurityContract contract;
  contract.tee_wid = 1;
  contract.monitor_wid = 0;
  contract.regions = {
      SecurityRegion{ContractKind::MONITOR_FIRMWARE,
                     PhysicalRange::make(0x80000000U, 0x80010000U), 0, false},
      SecurityRegion{ContractKind::TEE_PRIVATE,
                     PhysicalRange::make(0x90000000U, 0x90010000U), 0, false},
      SecurityRegion{ContractKind::SUPERVISOR_CODE,
                     PhysicalRange::make(0x80200000U, 0x80210000U), 0, false},
      SecurityRegion{ContractKind::SUPERVISOR_DATA,
                     PhysicalRange::make(0x80210000U, 0x80220000U), 0, false},
      SecurityRegion{ContractKind::USER_MEMORY,
                     PhysicalRange::make(0x80300000U, 0x80400000U), 0, false},
  };
  return contract;
}

const AtomicRegion* find_atom(const AuditReport& report, std::uint64_t begin) {
  for (const AtomicRegion& atom : report.atomic_regions) {
    if (atom.range.begin == begin) {
      return &atom;
    }
  }
  return nullptr;
}

void test_address_decoding() {
  const DecodedAddress napot =
      decode_address(MatchMode::NAPOT, napot_addr(0x4000U, 64U), 0U, true);
  CHECK(napot.valid());
  CHECK_U64(napot.range.begin, 0x4000U);
  CHECK_U64(napot.range.end, 0x4040U);
  CHECK(!napot.range.end_at_2_64);

  const DecodedAddress full =
      decode_address(MatchMode::NAPOT, UINT64_MAX, 0U, true);
  CHECK(full.valid());
  CHECK_U64(full.range.begin, 0U);
  CHECK(full.range.end_at_2_64);

  const DecodedAddress largest_power_of_two =
      decode_address(MatchMode::NAPOT, (std::uint64_t{1} << 61U) - 1U, 0U, true);
  CHECK(largest_power_of_two.valid());
  CHECK_U64(largest_power_of_two.range.begin, 0U);
  CHECK(largest_power_of_two.range.end_at_2_64);

  const DecodedAddress na4 =
      decode_address(MatchMode::NA4, 0x100U, 0U, true);
  CHECK(na4.valid());
  CHECK_U64(na4.range.begin, 0x400U);
  CHECK_U64(na4.range.end, 0x404U);

  const DecodedAddress tor_first =
      decode_address(MatchMode::TOR, 0x100U, 0U, true);
  CHECK(tor_first.valid());
  CHECK_U64(tor_first.range.begin, 0U);
  CHECK_U64(tor_first.range.end, 0x400U);

  const DecodedAddress tor =
      decode_address(MatchMode::TOR, 0x200U, 0x100U, false);
  CHECK(tor.valid());
  CHECK_U64(tor.range.begin, 0x400U);
  CHECK_U64(tor.range.end, 0x800U);

  const DecodedAddress reversed =
      decode_address(MatchMode::TOR, 0x80U, 0x100U, false);
  CHECK(!reversed.valid());
  CHECK(reversed.failure == DecodeFailure::TOR_REVERSED);

  const DecodedAddress first_zero =
      decode_address(MatchMode::TOR, 0U, 0U, true);
  CHECK(!first_zero.valid());
  CHECK(first_zero.failure == DecodeFailure::TOR_REVERSED);

  const DecodedAddress top =
      decode_address(MatchMode::TOR, std::uint64_t{1} << 62U, 1U, false);
  CHECK(top.valid());
  CHECK_U64(top.range.begin, 4U);
  CHECK(top.range.end_at_2_64);
}

void test_reserved_encoding_and_priority() {
  PmpSnapshot invalid_snapshot;
  invalid_snapshot.count = 1;
  invalid_snapshot.entries[0] =
      PmpEntry{pmp_cfg(false, false, true, false, MatchMode::NA4), 0x100U};
  const PmpDecodeResult invalid = decode_pmp(invalid_snapshot);
  CHECK(!invalid.ok());
  CHECK(!invalid.findings.empty());
  CHECK(invalid.findings[0].code == FindingCode::INVALID_PMP_ENCODING);

  invalid_snapshot.mseccfg = kMseccfgMml;
  const PmpDecodeResult smepmp = decode_pmp(invalid_snapshot);
  CHECK(smepmp.ok());
  CHECK(smepmp.entries[0].enabled);

  PmpSnapshot off_snapshot;
  off_snapshot.count = 1;
  off_snapshot.entries[0] =
      PmpEntry{pmp_cfg(false, false, true, false, MatchMode::OFF), 0U};
  const PmpDecodeResult off_result = decode_pmp(off_snapshot);
  CHECK(!off_result.ok());
  CHECK(off_result.findings[0].code == FindingCode::INVALID_PMP_ENCODING);

  SpmpSnapshot invalid_spmp;
  invalid_spmp.count = 1;
  invalid_spmp.spmpswitch = 1U;
  invalid_spmp.entries[0] =
      SpmpEntry{spmp_cfg(false, false, true, false, false, false, MatchMode::NA4),
                0x100U};
  const SpmpDecodeResult invalid_spmp_result = decode_spmp(invalid_spmp);
  CHECK(!invalid_spmp_result.ok());
  CHECK(invalid_spmp_result.findings[0].code ==
        FindingCode::INVALID_SPMP_ENCODING);

  SystemSnapshot priority;
  priority.pmp.mseccfg = kMseccfgMml | kMseccfgMmwp;
  priority.pmp.count = 2;
  priority.pmp.entries[0] =
      PmpEntry{pmp_cfg(false, true, false, false, MatchMode::NA4), 0x200U};
  priority.pmp.entries[1] =
      PmpEntry{pmp_cfg(false, false, false, false, MatchMode::NA4), 0x201U};

  const AuditReport priority_report =
      audit_system(priority, SecurityContract{});
  const AtomicRegion* atom = find_atom(priority_report, 0x800U);
  CHECK(atom != nullptr);
  if (atom != nullptr) {
    CHECK(atom->permissions.supervisor.read);
    CHECK(!atom->permissions.supervisor.write);
    CHECK_U64(atom->permissions.pmp_supervisor_index, 0U);
  }
}

void test_valid_configuration() {
  const SystemSnapshot snapshot = make_valid_system();
  const SecurityContract contract = make_contract();
  const AuditReport report = audit_system(snapshot, contract);

  for (const Finding& finding : report.findings) {
    std::cerr << "unexpected finding: " << to_string(finding.code) << " at 0x"
              << std::hex << finding.range.begin << "-0x" << finding.range.end
              << std::dec << " entry=" << finding.entry_index
              << " shadowed_by=" << finding.shadowing_entry_index
              << " layer=" << static_cast<unsigned>(finding.layer) << '\n';
  }
  CHECK(report.ok());
  CHECK(report.findings.empty());
  CHECK(!report.atomic_regions.empty());
  CHECK(report.pmp_decode.ok());
  CHECK(report.spmp_decode.ok());
}

void test_rlb_and_mmwp_failures() {
  SystemSnapshot snapshot = make_valid_system();
  snapshot.pmp.mseccfg |= kMseccfgRlb;
  AuditReport report = audit_system(snapshot, make_contract());
  CHECK(!report.ok());
  CHECK(report.has(FindingCode::RLB_SET));

  snapshot = make_valid_system();
  snapshot.pmp.mseccfg &= ~kMseccfgMmwp;
  report = audit_system(snapshot, make_contract());
  CHECK(!report.ok());
  CHECK(report.has(FindingCode::MMWP_DISABLED));
}

void test_unlocked_firmware() {
  SystemSnapshot snapshot = make_valid_system();
  snapshot.pmp.entries[0].cfg =
      pmp_cfg(false, true, false, true, MatchMode::NAPOT);
  const AuditReport report = audit_system(snapshot, make_contract());
  CHECK(!report.ok());
  CHECK(report.has(FindingCode::SECURE_FIRMWARE_ENTRY_NOT_LOCKED));
  CHECK(report.has(FindingCode::CONFIDENTIAL_REGION_EXPOSED));
}

void test_shadowed_protection() {
  SystemSnapshot snapshot = make_valid_system();
  for (std::size_t i = snapshot.pmp.count; i > 0U; --i) {
    snapshot.pmp.entries[i] = snapshot.pmp.entries[i - 1U];
  }
  snapshot.pmp.count = 7;
  snapshot.pmp.entries[0] =
      PmpEntry{pmp_cfg(false, true, true, false, MatchMode::NAPOT),
               napot_addr(0x90000000U, 0x2000000U)};

  const AuditReport report = audit_system(snapshot, make_contract());
  CHECK(!report.ok());
  CHECK(report.has(FindingCode::SHADOWED_PROTECTION_ENTRY));
  CHECK(report.has(FindingCode::CONFIDENTIAL_REGION_EXPOSED));
}

void test_worldguard_wid_leak() {
  SystemSnapshot snapshot = make_valid_system();
  snapshot.worldguard.entries[0].read_wids |= wid_mask(7);
  const AuditReport report = audit_system(snapshot, make_contract());
  CHECK(!report.ok());
  CHECK(report.has(FindingCode::UNAUTHORIZED_WID_ACCESS));

  bool found_leak = false;
  for (const Finding& finding : report.findings) {
    if (finding.code == FindingCode::UNAUTHORIZED_WID_ACCESS &&
        finding.permissions.read && (finding.wid_mask & wid_mask(7)) != 0) {
      found_leak = true;
    }
  }
  CHECK(found_leak);
}

void test_wx_violation() {
  SystemSnapshot snapshot = make_valid_system();
  snapshot.pmp.entries[4].cfg =
      pmp_cfg(false, true, true, true, MatchMode::NAPOT);
  snapshot.spmp.entries[1].cfg =
      spmp_cfg(true, true, true, true, false, false, MatchMode::NAPOT);
  const AuditReport report = audit_system(snapshot, make_contract());
  CHECK(!report.ok());
  CHECK(report.has(FindingCode::WX_VIOLATION));
}

void test_spmp_sum_behavior() {
  SystemSnapshot snapshot;
  snapshot.pmp.mseccfg = kMseccfgMmwp;
  snapshot.pmp.count = 1;
  snapshot.pmp.entries[0] =
      PmpEntry{pmp_cfg(false, true, true, true, MatchMode::NAPOT),
               napot_addr(0U, 0x1000U)};
  snapshot.spmp.count = 1;
  snapshot.spmp.spmpswitch = 1U;
  snapshot.spmp.entries[0] =
      SpmpEntry{spmp_cfg(true, true, true, true, true, false, MatchMode::NAPOT),
                napot_addr(0U, 0x1000U)};

  AuditReport report = audit_system(snapshot, SecurityContract{});
  const AtomicRegion* atom = find_atom(report, 0U);
  CHECK(atom != nullptr);
  if (atom != nullptr) {
    CHECK(!atom->permissions.supervisor.any());
    CHECK(atom->permissions.user.read);
    CHECK(atom->permissions.user.write);
    CHECK(atom->permissions.user.execute);
  }

  snapshot.spmp.sstatus_sum = true;
  report = audit_system(snapshot, SecurityContract{});
  atom = find_atom(report, 0U);
  CHECK(atom != nullptr);
  if (atom != nullptr) {
    CHECK(atom->permissions.supervisor.read);
    CHECK(atom->permissions.supervisor.write);
    CHECK(!atom->permissions.supervisor.execute);
  }
}

}  // namespace

int main() {
  test_address_decoding();
  test_reserved_encoding_and_priority();
  test_valid_configuration();
  test_rlb_and_mmwp_failures();
  test_unlocked_firmware();
  test_shadowed_protection();
  test_worldguard_wid_leak();
  test_wx_violation();
  test_spmp_sum_behavior();

  if (g_failures != 0) {
    std::cerr << g_failures << " test check(s) failed\n";
    return 1;
  }
  std::cout << "all rvsec security audit tests passed\n";
  return 0;
}
