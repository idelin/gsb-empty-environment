#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace rvsec {

inline constexpr std::size_t kMaxPmpEntries = 64;
inline constexpr std::size_t kMaxSpmpEntries = 64;
inline constexpr std::size_t kMaxWorldGuardEntries = 64;
inline constexpr std::size_t kNoIndex = static_cast<std::size_t>(-1);

inline constexpr std::uint64_t kPmpRead = std::uint64_t{1} << 0;
inline constexpr std::uint64_t kPmpWrite = std::uint64_t{1} << 1;
inline constexpr std::uint64_t kPmpExecute = std::uint64_t{1} << 2;
inline constexpr std::uint64_t kPmpAddressMask = std::uint64_t{3} << 3;
inline constexpr std::uint64_t kPmpLock = std::uint64_t{1} << 7;

inline constexpr std::uint64_t kSpmpRead = kPmpRead;
inline constexpr std::uint64_t kSpmpWrite = kPmpWrite;
inline constexpr std::uint64_t kSpmpExecute = kPmpExecute;
inline constexpr std::uint64_t kSpmpAddressMask = kPmpAddressMask;
inline constexpr std::uint64_t kSpmpLock = kPmpLock;
inline constexpr std::uint64_t kSpmpU = std::uint64_t{1} << 8;
inline constexpr std::uint64_t kSpmpShared = std::uint64_t{1} << 9;
inline constexpr std::uint64_t kSpmpLegacyShared = std::uint64_t{1} << 5;

inline constexpr std::uint64_t kMseccfgMml = std::uint64_t{1} << 0;
inline constexpr std::uint64_t kMseccfgMmwp = std::uint64_t{1} << 1;
inline constexpr std::uint64_t kMseccfgRlb = std::uint64_t{1} << 2;

using Wid = std::uint64_t;
using WidMask = std::uint64_t;

inline constexpr Wid WID_TEE = 1;

constexpr WidMask wid_mask(Wid wid) {
  return wid < 64U ? (std::uint64_t{1} << static_cast<unsigned>(wid)) : WidMask{0};
}

enum class AccessType : std::uint8_t { READ = 0, WRITE = 1, EXECUTE = 2 };

enum class MatchMode : std::uint8_t {
  OFF = 0,
  TOR = 1,
  NA4 = 2,
  NAPOT = 3,
};

struct AccessPermissions {
  bool read = false;
  bool write = false;
  bool execute = false;

  constexpr bool allows(AccessType access) const {
    switch (access) {
      case AccessType::READ:
        return read;
      case AccessType::WRITE:
        return write;
      case AccessType::EXECUTE:
        return execute;
    }
    return false;
  }

  constexpr bool any() const { return read || write || execute; }
  constexpr bool none() const { return !any(); }
};

constexpr bool operator==(const AccessPermissions& lhs, const AccessPermissions& rhs) {
  return lhs.read == rhs.read && lhs.write == rhs.write && lhs.execute == rhs.execute;
}

constexpr bool operator!=(const AccessPermissions& lhs, const AccessPermissions& rhs) {
  return !(lhs == rhs);
}

constexpr AccessPermissions permissions(bool read, bool write, bool execute) {
  return AccessPermissions{read, write, execute};
}

constexpr AccessPermissions all_permissions() {
  return permissions(true, true, true);
}

constexpr AccessPermissions no_permissions() {
  return AccessPermissions{};
}

struct PhysicalRange {
  std::uint64_t begin = 0;
  std::uint64_t end = 0;
  bool end_at_2_64 = false;

  static constexpr PhysicalRange full() {
    return PhysicalRange{0, 0, true};
  }

  static constexpr PhysicalRange make(std::uint64_t first, std::uint64_t last) {
    return PhysicalRange{first, last, false};
  }

  static constexpr PhysicalRange inclusive(std::uint64_t first, std::uint64_t last) {
    if (first > last) {
      return PhysicalRange{0, 0, false};
    }
    if (last == UINT64_MAX) {
      return PhysicalRange{first, 0, true};
    }
    return PhysicalRange{first, last + 1U, false};
  }

  constexpr bool empty() const {
    return !end_at_2_64 && begin >= end;
  }

  constexpr bool contains(std::uint64_t address) const {
    if (end_at_2_64) {
      return address >= begin;
    }
    return address >= begin && address < end;
  }

  constexpr bool contains(const PhysicalRange& other) const {
    if (other.empty()) {
      return true;
    }
    if (other.begin < begin) {
      return false;
    }
    if (end_at_2_64) {
      return true;
    }
    if (other.end_at_2_64) {
      return false;
    }
    return other.end <= end;
  }

  constexpr bool overlaps(const PhysicalRange& other) const {
    if (empty() || other.empty()) {
      return false;
    }
    if (other.begin < begin) {
      if (other.end_at_2_64) {
        return true;
      }
      return begin < other.end;
    }
    if (end_at_2_64) {
      return true;
    }
    return other.begin < end;
  }

  constexpr PhysicalRange intersection(const PhysicalRange& other) const {
    if (!overlaps(other)) {
      return PhysicalRange{};
    }
    const std::uint64_t first = begin > other.begin ? begin : other.begin;
    if (end_at_2_64 && other.end_at_2_64) {
      return PhysicalRange{first, 0, true};
    }
    if (end_at_2_64) {
      return PhysicalRange{first, other.end, false};
    }
    if (other.end_at_2_64) {
      return PhysicalRange{first, end, false};
    }
    return PhysicalRange{first, end < other.end ? end : other.end, false};
  }
};

struct PmpEntry {
  std::uint8_t cfg = 0;
  std::uint64_t addr = 0;
};

struct SpmpEntry {
  std::uint16_t cfg = 0;
  std::uint64_t addr = 0;
};

struct PmpSnapshot {
  std::array<PmpEntry, kMaxPmpEntries> entries{};
  std::size_t count = kMaxPmpEntries;
  std::uint64_t mseccfg = 0;
};

struct SpmpSnapshot {
  std::array<SpmpEntry, kMaxSpmpEntries> entries{};
  std::size_t count = kMaxSpmpEntries;
  std::uint64_t spmpswitch = 0;
  bool sstatus_sum = false;
};

struct WorldGuardEntry {
  PhysicalRange range{};
  WidMask read_wids = 0;
  WidMask write_wids = 0;
  WidMask execute_wids = 0;
};

struct WorldGuardSnapshot {
  std::array<WorldGuardEntry, kMaxWorldGuardEntries> entries{};
  std::size_t count = 0;
  Wid mlwid = 0;
  Wid slwid = 0;
  Wid ulwid = 0;
  WidMask default_read_wids = 0;
  WidMask default_write_wids = 0;
  WidMask default_execute_wids = 0;
};

struct SystemSnapshot {
  PmpSnapshot pmp{};
  SpmpSnapshot spmp{};
  WorldGuardSnapshot worldguard{};
};

struct PmpConfig {
  bool read = false;
  bool write = false;
  bool execute = false;
  bool locked = false;
  MatchMode mode = MatchMode::OFF;
};

struct SpmpConfig {
  bool read = false;
  bool write = false;
  bool execute = false;
  bool locked = false;
  bool user = false;
  bool shared = false;
  MatchMode mode = MatchMode::OFF;
};

PmpConfig parse_pmp_config(std::uint8_t cfg);
SpmpConfig parse_spmp_config(std::uint16_t cfg);

enum class DecodeFailure : std::uint8_t {
  NONE = 0,
  TOR_REVERSED = 1,
  ADDRESS_OVERFLOW = 2,
};

struct DecodedAddress {
  MatchMode mode = MatchMode::OFF;
  PhysicalRange range{};
  DecodeFailure failure = DecodeFailure::NONE;

  constexpr bool valid() const { return failure == DecodeFailure::NONE; }
  constexpr bool active() const { return mode != MatchMode::OFF; }
};

DecodedAddress decode_address(MatchMode mode, std::uint64_t address,
                              std::uint64_t previous_address, bool first_entry);

enum class FindingCode : std::uint8_t {
  OK = 0,
  INVALID_PMP_ENCODING,
  INVALID_SPMP_ENCODING,
  INVALID_TOR_RANGE,
  ADDRESS_OVERFLOW,
  RLB_SET,
  MMWP_DISABLED,
  SECURE_FIRMWARE_ENTRY_NOT_LOCKED,
  SHADOWED_PROTECTION_ENTRY,
  UNAUTHORIZED_WID_ACCESS,
  CONFIDENTIAL_REGION_EXPOSED,
  WX_VIOLATION,
  M_EXECUTES_SU_WRITABLE,
  INVALID_WORLDGUARD_RANGE,
  INVALID_CONTRACT_RANGE,
};

enum class Severity : std::uint8_t { INFO = 0, WARNING = 1, ERROR = 2 };
enum class AuditLayer : std::uint8_t { PMP = 0, SPMP = 1, WORLDGUARD = 2, CONTRACT = 3, SYSTEM = 4 };

struct Finding {
  FindingCode code = FindingCode::OK;
  Severity severity = Severity::ERROR;
  AuditLayer layer = AuditLayer::SYSTEM;
  std::size_t entry_index = kNoIndex;
  std::size_t shadowing_entry_index = kNoIndex;
  PhysicalRange range{};
  AccessPermissions permissions{};
  WidMask wid_mask = 0;
  std::string message;
};

struct DecodedPmpEntry {
  std::size_t index = kNoIndex;
  PmpConfig config{};
  std::uint8_t cfg = 0;
  std::uint64_t addr = 0;
  PhysicalRange range{};
  bool enabled = false;
  bool valid = true;
};

struct DecodedSpmpEntry {
  std::size_t index = kNoIndex;
  SpmpConfig config{};
  std::uint16_t cfg = 0;
  std::uint64_t addr = 0;
  PhysicalRange range{};
  bool enabled = false;
  bool valid = true;
};

struct PmpDecodeResult {
  std::array<DecodedPmpEntry, kMaxPmpEntries> entries{};
  std::size_t count = 0;
  std::vector<Finding> findings;

  bool ok() const;
};

struct SpmpDecodeResult {
  std::array<DecodedSpmpEntry, kMaxSpmpEntries> entries{};
  std::size_t count = 0;
  std::vector<Finding> findings;

  bool ok() const;
};

PmpDecodeResult decode_pmp(const PmpSnapshot& snapshot);
SpmpDecodeResult decode_spmp(const SpmpSnapshot& snapshot);

enum class ContractKind : std::uint8_t {
  MONITOR_FIRMWARE = 0,
  TEE_PRIVATE = 1,
  SUPERVISOR_CODE = 2,
  SUPERVISOR_DATA = 3,
  USER_MEMORY = 4,
};

struct SecurityRegion {
  ContractKind kind = ContractKind::SUPERVISOR_DATA;
  PhysicalRange range{};
  WidMask authorized_wids = 0;
  bool authorized_wids_explicit = false;
};

struct SecurityContract {
  std::vector<SecurityRegion> regions;
  Wid tee_wid = 1;
  Wid monitor_wid = 0;
  bool require_mmwp = true;
  bool require_rlb_clear = true;
  bool require_secure_firmware_locked = true;
  bool require_wx = true;
  bool check_wid_isolation = true;
};

struct AtomicPermissions {
  AccessPermissions machine{};
  AccessPermissions supervisor{};
  AccessPermissions user{};
  std::size_t pmp_machine_index = kNoIndex;
  std::size_t pmp_supervisor_index = kNoIndex;
  std::size_t spmp_index = kNoIndex;
};

struct AtomicRegion {
  PhysicalRange range{};
  AtomicPermissions permissions{};
};

struct AuditReport {
  std::vector<Finding> findings;
  std::vector<AtomicRegion> atomic_regions;
  PmpDecodeResult pmp_decode;
  SpmpDecodeResult spmp_decode;

  bool ok() const;
  bool has(FindingCode code) const;
  std::size_t count(FindingCode code) const;
};

AuditReport audit_system(const SystemSnapshot& snapshot, const SecurityContract& contract);

class Auditor {
 public:
  explicit Auditor(SecurityContract contract = {});

  AuditReport audit(const SystemSnapshot& snapshot) const;

  const SecurityContract& contract() const { return contract_; }
  void set_contract(SecurityContract contract) { contract_ = std::move(contract); }

 private:
  SecurityContract contract_;
};

const char* to_string(FindingCode code);
const char* to_string(MatchMode mode);
const char* to_string(ContractKind kind);

}  // namespace rvsec
