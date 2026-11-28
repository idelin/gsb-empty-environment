// SPDX-License-Identifier: MIT
//
// hvgate - lightweight pre-VMLAUNCH security gate for a Type-1 hypervisor.
//
// Pure C++17, no external dependency. Before a guest is allowed to run it
// validates:
//   1. VMCS control snapshot consistency against host capability MSRs.
//   2. The 4-level EPT page table (permissions, reserved bits, isolation).
//   3. MSR (4 KiB) and I/O (8 KiB) interception bitmaps.
//
// Every check returns a Report; an empty report means the gate is passed.
// No check ever throws or aborts.
#ifndef HVGATE_HVGATE_H
#define HVGATE_HVGATE_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace hvgate {

// ---------------------------------------------------------------------------
// Intel SDM constants (vol. 3, chapters 24-26).
// ---------------------------------------------------------------------------

// Pin-based VM-execution controls.
inline constexpr std::uint32_t PIN_EXTERNAL_INTERRUPT_EXITING = 1u << 0;
inline constexpr std::uint32_t PIN_NMI_EXITING = 1u << 3;
inline constexpr std::uint32_t PIN_VIRTUAL_NMIS = 1u << 5;

// Primary processor-based VM-execution controls.
inline constexpr std::uint32_t CPU_UNCONDITIONAL_IO_EXITING = 1u << 24;
inline constexpr std::uint32_t CPU_USE_IO_BITMAPS = 1u << 25;
inline constexpr std::uint32_t CPU_USE_MSR_BITMAPS = 1u << 28;
inline constexpr std::uint32_t CPU_ACTIVATE_SECONDARY = 1u << 31;
inline constexpr std::uint32_t CPU_INVD_EXITING = 1u << 9;
inline constexpr std::uint32_t CPU_MOV_DR_EXITING = 1u << 16;

// Secondary processor-based VM-execution controls.
inline constexpr std::uint32_t CPU2_ENABLE_EPT = 1u << 1;
inline constexpr std::uint32_t CPU2_ENABLE_VPID = 1u << 5;
inline constexpr std::uint32_t CPU2_UNRESTRICTED_GUEST = 1u << 7;
inline constexpr std::uint32_t CPU2_WBINVD_EXITING = 1u << 10;

// VM-exit / VM-entry controls.
inline constexpr std::uint32_t EXIT_HOST_ADDR_SPACE_SIZE = 1u << 9;
inline constexpr std::uint32_t ENTRY_IA32E_MODE_GUEST = 1u << 9;

// EPT paging-structure entry bits.
inline constexpr std::uint64_t EPT_R = 1ull << 0;
inline constexpr std::uint64_t EPT_W = 1ull << 1;
inline constexpr std::uint64_t EPT_X = 1ull << 2;
inline constexpr std::uint64_t EPT_MEM_TYPE_MASK = 0x7ull << 3;
inline constexpr std::uint64_t EPT_PAT_IGNORE = 1ull << 6;
inline constexpr std::uint64_t EPT_LARGE_PAGE = 1ull << 7;
inline constexpr std::uint64_t EPT_ACCESSED = 1ull << 8;
inline constexpr std::uint64_t EPT_DIRTY = 1ull << 9;
inline constexpr std::uint64_t EPT_EXEC_ONLY = 1ull << 10;

// EPTP layout.
inline constexpr std::uint64_t EPTP_MEM_TYPE_WB = 6ull;
inline constexpr std::uint64_t EPTP_WALK_LENGTH_4 = 3ull << 3; // encoded N-1
inline constexpr std::uint64_t EPTP_ENABLE_AD = 1ull << 6;
inline constexpr std::uint64_t EPTP_ENABLE_SSS = 1ull << 11;

// Bitmap sizes (Intel SDM 24.6.2 / 24.6.3).
inline constexpr std::size_t MSR_BITMAP_SIZE = 4096;
inline constexpr std::size_t IO_BITMAP_SIZE = 8192;

// Well-known host-sensitive MSRs.
inline constexpr std::uint32_t MSR_IA32_LSTAR = 0xC0000082u;
inline constexpr std::uint32_t MSR_IA32_SYSENTER_EIP = 0x00000176u;
inline constexpr std::uint32_t MSR_IA32_PAT = 0x00000277u;
inline constexpr std::uint32_t MSR_IA32_EFER = 0xC0000080u;

// ---------------------------------------------------------------------------
// Findings.
// ---------------------------------------------------------------------------

enum class ViolationCode {
  Ok = 0,
  // VMCS.
  VmcsIllegalPinBits,
  VmcsIllegalPrimaryBits,
  VmcsIllegalSecondaryBits,
  VmcsIllegalExitBits,
  VmcsIllegalEntryBits,
  VmcsMissingMandatoryControl,
  VmcsForbiddenControlSet,
  VmcsCr0FixedViolation,
  VmcsCr4FixedViolation,
  VmcsEptpIllegalMemoryType,
  VmcsEptpIllegalWalkLength,
  VmcsEptpReservedBitSet,
  VmcsEptpAddrBeyondMaxphyaddr,
  VmcsVpidOutOfRange,
  VmcsBitmapPointerMisaligned,
  // EPT.
  EptReadFailed,
  EptMisconfigWWithoutR,
  EptIllegalMemoryType,
  EptReservedBitSet,
  EptAddrBeyondMaxphyaddr,
  EptProtectedMapping,
  EptUnauthorizedMmio,
  EptLargePageCrossesBoundary,
  EptCrossVmWritableAlias,
  EptTableDepthExceeded,
  // MSR bitmap.
  MsrBitmapSizeInvalid,
  MsrWriteNotIntercepted,
  MsrReadNotIntercepted,
  MsrNotCoveredByBitmap,
  // I/O bitmap.
  IoBitmapSizeInvalid,
  IoPortNotIntercepted,
};

const char* violation_name(ViolationCode code) noexcept;

struct Violation {
  ViolationCode code = ViolationCode::Ok;
  std::string message;
  std::uint64_t gpa = 0; // GPA context (EPT checks), 0 otherwise.
  std::uint64_t hpa = 0; // HPA context (EPT checks), 0 otherwise.

  Violation() = default;
  Violation(ViolationCode c, std::string msg) : code(c), message(std::move(msg)) {}
  Violation(ViolationCode c, std::string msg, std::uint64_t g, std::uint64_t h)
      : code(c), message(std::move(msg)), gpa(g), hpa(h) {}
};

struct Report {
  std::vector<Violation> violations;

  bool ok() const noexcept { return violations.empty(); }
  explicit operator bool() const noexcept { return ok(); }
  const Violation* find(ViolationCode code) const noexcept;
  bool has(ViolationCode code) const noexcept { return find(code) != nullptr; }
};

// ---------------------------------------------------------------------------
// VMCS snapshot and host capability MSRs.
// ---------------------------------------------------------------------------

// A capability MSR (e.g. IA32_VMX_TRUE_PINBASED_CTLS) is split into a
// must-be-0 mask (low 32 bits) and a must-be-1 mask (high 32 bits).
struct VmxControlCapability {
  std::uint32_t must_be_zero = 0;
  std::uint32_t must_be_one = 0;
};

struct VmxCapabilities {
  VmxControlCapability pin;
  VmxControlCapability primary;
  VmxControlCapability secondary;
  VmxControlCapability exit;
  VmxControlCapability entry;
  // IA32_VMX_CR0_FIXED0 / FIXED1 and the CR4 equivalents.
  std::uint64_t cr0_fixed0 = 0;
  std::uint64_t cr0_fixed1 = ~0ull;
  std::uint64_t cr4_fixed0 = 0;
  std::uint64_t cr4_fixed1 = ~0ull;
  // Physical address width supported by the implementation.
  std::uint8_t max_phyaddr_bits = 39;
  // True when the EPT accessed/dirty extension is advertised.
  bool ept_ad_supported = false;
};

struct CrFixedPair {
  std::uint64_t mask = 0;        // Guest/Host mask.
  std::uint64_t read_shadow = 0; // Guest/Host read shadow.
};

struct VmcsSnapshot {
  std::uint32_t pin_based_ctls = 0;
  std::uint32_t primary_proc_ctls = 0;
  std::uint32_t secondary_proc_ctls = 0;
  std::uint32_t vmexit_ctls = 0;
  std::uint32_t vmentry_ctls = 0;

  CrFixedPair cr0_guest;
  CrFixedPair cr0_host;
  CrFixedPair cr4_guest;
  CrFixedPair cr4_host;

  std::uint64_t eptp = 0;
  std::uint16_t vpid = 0;

  std::uint64_t msr_bitmap_pa = 0;
  std::uint64_t io_bitmap_a_pa = 0;
  std::uint64_t io_bitmap_b_pa = 0;
};

// ---------------------------------------------------------------------------
// Policy (what the gate must enforce).
// ---------------------------------------------------------------------------

struct MsrRequirement {
  std::uint32_t msr = 0;
  bool intercept_write = true;
  bool intercept_read = false;
};

struct PortRange {
  std::uint16_t first = 0;
  std::uint16_t last = 0; // inclusive
};

enum class ProtectedKind {
  HypervisorMemory,
  VmcsRegion,
  MsrBitmapPage,
  IoBitmapPage,
};

struct ProtectedRange {
  std::uint64_t base_hpa = 0;
  std::uint64_t last_hpa = 0; // inclusive
  ProtectedKind kind = ProtectedKind::HypervisorMemory;
};

// An explicitly authorized MMIO aperture. A mapping that does not land in
// protected RAM/structures or these apertures is rejected when
// enforce_authorized_phys is set.
struct MmioRange {
  std::uint64_t base_hpa = 0;
  std::uint64_t last_hpa = 0; // inclusive
};

struct GatePolicy {
  // Mandatory primary/secondary bits.
  std::uint32_t require_primary =
      CPU_USE_MSR_BITMAPS | CPU_USE_IO_BITMAPS | CPU_ACTIVATE_SECONDARY |
      CPU_INVD_EXITING;
  std::uint32_t require_secondary = CPU2_ENABLE_EPT | CPU2_WBINVD_EXITING;
  // Bits that must never be set. Unrestricted guest is rejected by default so
  // the guest cannot run without the expected interception posture.
  std::uint32_t forbid_secondary = CPU2_UNRESTRICTED_GUEST;

  bool require_host_address_space_size = true;
  bool enforce_eptp_wb = true;
  bool enforce_4_level_walk = true;
  // When true, every mapped HPA must land in an authorized MMIO aperture or
  // inside a protected range. Off by default: ordinary guest RAM outside the
  // MMIO apertures is legitimate; enable it for strict default-deny platforms.
  bool enforce_authorized_phys = false;

  std::vector<MsrRequirement> sensitive_msrs;
  std::vector<PortRange> restricted_ports;
  std::vector<ProtectedRange> protected_ranges;
  std::vector<MmioRange> authorized_mmio;

  // Preloaded with the canonical sensitive MSRs and the PCI config
  // (0xCF8-0xCFF) / CMOS (0x70-0x71) restricted port windows.
  static GatePolicy strict_default();
};

// ---------------------------------------------------------------------------
// Physical memory callback used to walk EPT.
// ---------------------------------------------------------------------------

// Reads an 8-byte EPT entry at host physical address `pa`. Returns false when
// the address cannot be read; the gate then reports EptReadFailed.
using PhysRead8 =
    std::function<bool(std::uint64_t pa, std::uint64_t* value)>;

struct EptMapping {
  std::uint64_t gpa_first = 0;
  std::uint64_t gpa_last = 0; // inclusive
  std::uint64_t hpa_first = 0;
  std::uint64_t hpa_last = 0; // inclusive
  bool read = false;
  bool write = false;
  bool execute = false;
  std::uint8_t memory_type = 0;
};

// Proves two VMs never hold a writable alias to the same host physical
// frame. Read-only sharing (e.g. firmware blobs) is allowed.
class SharedPageRegistry {
 public:
  // Records every writable 4 KiB frame reachable by `vm_id`.
  void record_writable(std::uint64_t vm_id, std::uint64_t frame_hpa);
  // Returns the conflicting VM id when the frame is already writable.
  bool find_writable_owner(std::uint64_t frame_hpa,
                           std::uint64_t* owner_vm_id) const;
  void clear() noexcept { owners_.clear(); }
  std::size_t size() const noexcept { return owners_.size(); }

 private:
  // Sorted frame -> owning VM id.
  std::vector<std::pair<std::uint64_t, std::uint64_t>> owners_;
};

// ---------------------------------------------------------------------------
// Audit entry points.
// ---------------------------------------------------------------------------

// 1. VMCS control snapshot.
Report audit_vmcs(const VmcsSnapshot& snap, const VmxCapabilities& caps,
                  const GatePolicy& policy);

// 2. EPT. The registry pointer is optional; when non-null every writable
// frame is registered and cross-VM aliases are reported.
Report audit_ept(const VmcsSnapshot& snap, const VmxCapabilities& caps,
                 const GatePolicy& policy, PhysRead8 read8,
                 SharedPageRegistry* registry, std::uint64_t vm_id,
                 std::vector<EptMapping>* merged_mappings);

// 3a. 4 KiB MSR bitmap.
Report audit_msr_bitmap(const std::uint8_t* bitmap, std::size_t size,
                        const GatePolicy& policy);

// 3b. 8 KiB I/O bitmap (A: 0x0000-0x7FFF, B: 0x8000-0xFFFF).
Report audit_io_bitmap(const std::uint8_t* bitmap, std::size_t size,
                       const GatePolicy& policy);

// Whole-gate check: runs every audit above.
Report run_prelaunch_gate(const VmcsSnapshot& snap,
                          const VmxCapabilities& caps,
                          const GatePolicy& policy, PhysRead8 read8,
                          const std::uint8_t* msr_bitmap,
                          std::size_t msr_size,
                          const std::uint8_t* io_bitmap,
                          std::size_t io_size, SharedPageRegistry* registry,
                          std::uint64_t vm_id);

} // namespace hvgate

#endif // HVGATE_HVGATE_H
