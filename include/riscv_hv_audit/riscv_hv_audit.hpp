#ifndef RISCV_HV_AUDIT_RISCV_HV_AUDIT_HPP
#define RISCV_HV_AUDIT_RISCV_HV_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace riscv_hv {

constexpr std::uint64_t kPageSize = 4096U;
constexpr std::uint64_t kPageShift = 12U;
constexpr std::uint64_t kGStageRootAlignmentBytes = 16U * 1024U;

enum class Severity : std::uint8_t {
  Warning = 0,
  Error = 1,
};

enum class Stage : std::uint8_t {
  System = 0,
  Vs = 1,
  G = 2,
  Joint = 3,
};

enum class Pbmt : std::uint8_t {
  Pma = 0,       // 0b00: PMA / normal memory
  Nc = 1,        // 0b01: non-cacheable
  Io = 2,        // 0b10: I/O
  Reserved = 3,  // 0b11: reserved by Svpbmt
};

[[nodiscard]] const char* to_string(Pbmt value) noexcept;

// Decoded 64-bit RISC-V Sv48/Sv57 PTE. PBMT occupies [62:61], reserved bits
// [60:54], PPN [53:10], and N [63] (Svnapot, unsupported by this auditor).
struct DecodedPte {
  std::uint64_t raw = 0;
  std::uint64_t ppn = 0;
  std::uint8_t pbmt = 0;
  bool v = false;
  bool r = false;
  bool w = false;
  bool x = false;
  bool u = false;
  bool g = false;
  bool a = false;
  bool d = false;
  bool n = false;

  [[nodiscard]] bool has_reserved_bits() const noexcept {
    return (raw & (std::uint64_t{0x7F} << 54U)) != 0U;
  }
  [[nodiscard]] bool is_leaf() const noexcept {
    return v && (r || x);
  }
};

[[nodiscard]] DecodedPte decode_pte(std::uint64_t raw) noexcept;

// vsatp (RV64): MODE[63:60], ASID[59:44], PPN[43:0].
struct Vsatp {
  std::uint64_t raw = 0;
  std::uint8_t mode = 0;
  std::uint16_t asid = 0;
  std::uint64_t ppn = 0;
};

// hgatp (RV64): MODE[63:60], VMID[57:44], reserved[59:58], PPN[43:0].
struct Hgatp {
  std::uint64_t raw = 0;
  std::uint8_t mode = 0;
  std::uint16_t vmid = 0;
  std::uint64_t ppn = 0;

  [[nodiscard]] bool reserved_bits_set() const noexcept {
    return ((raw >> 58U) & 0x3U) != 0U;
  }
  [[nodiscard]] bool root_is_16k_aligned() const noexcept {
    return (ppn & 0x3U) == 0U;
  }
};

[[nodiscard]] Vsatp decode_vsatp(std::uint64_t raw) noexcept;
[[nodiscard]] Hgatp decode_hgatp(std::uint64_t raw) noexcept;

[[nodiscard]] bool is_supported_vs_mode(std::uint8_t mode) noexcept;
[[nodiscard]] bool is_supported_g_mode(std::uint8_t mode) noexcept;

using PhysReadFn = bool (*)(void* context, std::uint64_t address,
                            std::uint64_t* value);

// Callback-backed physical-memory view. Page-table reads are 8-byte aligned.
struct PhysMemory {
  void* context = nullptr;
  PhysReadFn read = nullptr;

  [[nodiscard]] bool read64(std::uint64_t address,
                            std::uint64_t& value) const noexcept {
    return read != nullptr && read(context, address, &value);
  }
  explicit operator bool() const noexcept { return read != nullptr; }
};

// Half-open physical interval: [base, base + size).
struct PhysRange {
  std::uint64_t base = 0;
  std::uint64_t size = 0;
};

[[nodiscard]] std::uint64_t range_end(PhysRange range) noexcept;
[[nodiscard]] bool ranges_overlap(PhysRange lhs, PhysRange rhs) noexcept;

struct AuditConfig {
  // Exclusive upper bound of the physical address space.
  std::uint64_t physical_limit = std::uint64_t{1} << 56U;
  // Hypervisor/M-mode regions protected by PMP; no guest mapping may cover them.
  std::vector<PhysRange> pmp_protected;
  // Normal RAM intervals used to reject PBMT=IO mappings into RAM.
  std::vector<PhysRange> ram_regions;
  // H-extension requires U=1 on every valid G-stage leaf.
  bool require_gstage_user = true;
  // Svnapot is not modelled by this auditor.
  bool reject_svnapot = true;
};

struct GuestSpec {
  std::uint64_t vsatp = 0;
  std::uint64_t hgatp = 0;
  std::string label;
};

enum class AuditCode : std::uint8_t {
  // CSR / root-table validation
  InvalidVsatpMode = 0,
  InvalidHgatpMode,
  HgatpReservedBitsNonzero,
  HgatpRootMisaligned,
  VsRootOutOfRange,
  GRootOutOfRange,

  // PTE validation
  PteReservedBitsNonzero,
  PteSvnapotUnsupported,
  PteWriteWithoutRead,
  NonLeafInvalid,
  LargePageMisaligned,
  PbmtReserved,
  IoLeafExecutable,
  GstageLeafUserClear,
  PhysicalReadFailure,
  PageTableOutOfRange,
  GpaOutOfRange,
  HpaOutOfRange,

  // VS x G joint audit
  GstageNotMapped,
  JointWriteExecute,
  KernelExecUserWritableAlias,
  UserWritableKernelExecAlias,
  PmpProtectedOverlap,
  IoMappedToRam,
  CrossVmidSharedWritable,
  DuplicateActiveVmid,
};

[[nodiscard]] const char* to_string(AuditCode code) noexcept;

struct Finding {
  AuditCode code = AuditCode::InvalidVsatpMode;
  Severity severity = Severity::Error;
  Stage stage = Stage::System;
  std::uint8_t level = 0;
  std::uint64_t va = 0;
  std::uint64_t gpa = 0;
  std::uint64_t hpa = 0;
  std::uint64_t pte = 0;
  std::string guest;
  std::string detail;
};

struct AuditReport {
  std::vector<Finding> findings;

  [[nodiscard]] bool ok() const noexcept;
  [[nodiscard]] bool has(AuditCode code) const noexcept;
  [[nodiscard]] std::size_t count(AuditCode code) const noexcept;
  [[nodiscard]] std::size_t error_count() const noexcept;
  [[nodiscard]] std::size_t warning_count() const noexcept;
  [[nodiscard]] const Finding* first(AuditCode code) const noexcept;

  void add(Finding finding);
};

// Audit one VS-stage / G-stage pair. Cross-VMID isolation is not applicable
// here, but within-guest privilege aliasing is checked.
[[nodiscard]] AuditReport audit_guest(const GuestSpec& guest,
                                      const PhysMemory& memory,
                                      const AuditConfig& config);

// Audit all guests and additionally reject writable HPA sharing between
// guests whose VMIDs differ.
[[nodiscard]] AuditReport audit_guests(const std::vector<GuestSpec>& guests,
                                       const PhysMemory& memory,
                                       const AuditConfig& config);

}  // namespace riscv_hv

#endif  // RISCV_HV_AUDIT_RISCV_HV_AUDIT_HPP
