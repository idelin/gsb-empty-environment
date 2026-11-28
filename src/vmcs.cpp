// SPDX-License-Identifier: MIT
#include "internal.h"

#include <string>

namespace hvgate {
namespace {

using detail::add;
using detail::bit32;
using detail::control_consistent;
using detail::high_reserved_mask;
using detail::is_4k_aligned;

void check_mandatory(Report& report, std::uint32_t actual,
                     std::uint32_t required, const char* group,
                     ViolationCode missing) {
  std::uint32_t gap = required & ~actual;
  if (gap != 0) {
    add(report, missing,
        std::string(group) + " controls missing required bit(s) 0x" +
            std::to_string(gap));
  }
}

// SDM 24.7: fixed0 bits must be 1 in both mask and shadow; fixed1 zero bits
// require mask=1 and shadow=0.
void check_cr_fixed(Report& report, const CrFixedPair& pair,
                    std::uint64_t fixed0, std::uint64_t fixed1,
                    const char* name, ViolationCode code) {
  std::uint64_t fixed0_violations =
      fixed0 & ~(pair.mask & pair.read_shadow);
  std::uint64_t fixed1_violations =
      (~fixed1) & ~(pair.mask & ~pair.read_shadow);
  std::uint64_t all = fixed0_violations | fixed1_violations;
  if (all != 0) {
    add(report, code,
        std::string(name) +
            " guest/host mask+read-shadow violate FIXED0/FIXED1 at 0x" +
            std::to_string(all));
  }
}

void audit_eptp(Report& report, const VmcsSnapshot& snap,
                const VmxCapabilities& caps, const GatePolicy& policy) {
  const std::uint64_t eptp = snap.eptp;
  const std::uint64_t mem_type = eptp & 0x7ull;

  if (policy.enforce_eptp_wb && mem_type != EPTP_MEM_TYPE_WB) {
    add(report, ViolationCode::VmcsEptpIllegalMemoryType,
        "EPTP memory type is " + std::to_string(mem_type) +
            ", write-back (6) is required");
  }

  const std::uint64_t walk_length = (eptp >> 3) & 0x7ull;
  if (policy.enforce_4_level_walk && walk_length != 3ull) {
    add(report, ViolationCode::VmcsEptpIllegalWalkLength,
        "EPTP walk length is " + std::to_string(walk_length + 1ull) +
            ", a 4-level walk (encoded 3) is required");
  }

  // Bits 6 (accessed/dirty enable) and 11 (sub-page write permissions) are
  // only legal when the implementation advertises them.
  std::uint64_t feature_reserved = 0;
  if (!caps.ept_ad_supported) {
    feature_reserved |= EPTP_ENABLE_AD;
  }
  feature_reserved |= EPTP_ENABLE_SSS; // Not supported by this gate.
  if ((eptp & feature_reserved) != 0) {
    add(report, ViolationCode::VmcsEptpReservedBitSet,
        "EPTP uses an unsupported/reserved feature bit (0x" +
            std::to_string(eptp & feature_reserved) + ")");
  }

  // Explicit reserved positions: 7, 8, 9, 10 and 12..maxphyaddr-1 handling
  // below covers the high half; bits 12..(M-1) hold the PML4 physical base.
  const std::uint64_t low_reserved =
      (1ull << 7) | (1ull << 8) | (1ull << 9) | (1ull << 10);
  if ((eptp & low_reserved) != 0) {
    add(report, ViolationCode::VmcsEptpReservedBitSet,
        "EPTP reserved low bit set (0x" +
            std::to_string(eptp & low_reserved) + ")");
  }

  const std::uint64_t high = high_reserved_mask(caps.max_phyaddr_bits);
  if ((eptp & high) != 0) {
    add(report, ViolationCode::VmcsEptpAddrBeyondMaxphyaddr,
        "EPTP sets bits at/above MAXPHYADDR (" +
            std::to_string(caps.max_phyaddr_bits) + ")");
  }

  // The PML4 physical base must itself be 4 KiB aligned.
  const std::uint64_t base =
      eptp & detail::phys_mask(caps.max_phyaddr_bits);
  if (!is_4k_aligned(base)) {
    add(report, ViolationCode::VmcsEptpReservedBitSet,
        "EPTP PML4 base physical address is not 4 KiB aligned");
  }
}

} // namespace

Report audit_vmcs(const VmcsSnapshot& snap, const VmxCapabilities& caps,
                  const GatePolicy& policy) {
  Report report;

  if (!control_consistent(snap.pin_based_ctls, caps.pin)) {
    add(report, ViolationCode::VmcsIllegalPinBits,
        "pin-based controls violate TRUE_CTLS must-0/must-1 masks");
  }
  if (!control_consistent(snap.primary_proc_ctls, caps.primary)) {
    add(report, ViolationCode::VmcsIllegalPrimaryBits,
        "primary processor-based controls violate TRUE_CTLS masks");
  }
  if (!control_consistent(snap.secondary_proc_ctls, caps.secondary)) {
    add(report, ViolationCode::VmcsIllegalSecondaryBits,
        "secondary processor-based controls violate TRUE_CTLS masks");
  }
  if (!control_consistent(snap.vmexit_ctls, caps.exit)) {
    add(report, ViolationCode::VmcsIllegalExitBits,
        "VM-exit controls violate TRUE_CTLS masks");
  }
  if (!control_consistent(snap.vmentry_ctls, caps.entry)) {
    add(report, ViolationCode::VmcsIllegalEntryBits,
        "VM-entry controls violate TRUE_CTLS masks");
  }

  // Mandatory interception posture.
  check_mandatory(report, snap.primary_proc_ctls, policy.require_primary,
                  "primary processor-based",
                  ViolationCode::VmcsMissingMandatoryControl);
  check_mandatory(report, snap.secondary_proc_ctls,
                  policy.require_secondary, "secondary processor-based",
                  ViolationCode::VmcsMissingMandatoryControl);

  if ((snap.secondary_proc_ctls & policy.forbid_secondary) != 0) {
    add(report, ViolationCode::VmcsForbiddenControlSet,
        "forbidden secondary control bit set (0x" +
            std::to_string(snap.secondary_proc_ctls &
                           policy.forbid_secondary) +
            ")");
  }

  // The secondary controls are only meaningful when the primary activate bit
  // is set; the mandatory check above already enforces that.
  if (policy.require_host_address_space_size &&
      !bit32(snap.vmexit_ctls, EXIT_HOST_ADDR_SPACE_SIZE)) {
    add(report, ViolationCode::VmcsMissingMandatoryControl,
        "VM-exit Host Address-Space Size must be 1");
  }

  check_cr_fixed(report, snap.cr0_guest, caps.cr0_fixed0, caps.cr0_fixed1,
                 "CR0 guest", ViolationCode::VmcsCr0FixedViolation);
  check_cr_fixed(report, snap.cr0_host, caps.cr0_fixed0, caps.cr0_fixed1,
                 "CR0 host", ViolationCode::VmcsCr0FixedViolation);
  check_cr_fixed(report, snap.cr4_guest, caps.cr4_fixed0, caps.cr4_fixed1,
                 "CR4 guest", ViolationCode::VmcsCr4FixedViolation);
  check_cr_fixed(report, snap.cr4_host, caps.cr4_fixed0, caps.cr4_fixed1,
                 "CR4 host", ViolationCode::VmcsCr4FixedViolation);

  audit_eptp(report, snap, caps, policy);

  // VPID 0 disables tagging; when EPT is on a non-zero VPID is expected, but
  // the architectural hard limit is simply 0..0xFFFF.
  if (snap.vpid > 0xFFFFu) {
    add(report, ViolationCode::VmcsVpidOutOfRange,
        "VPID exceeds 16-bit architectural range");
  }

  // Bitmap pointers must be 4 KiB aligned when the bitmaps are enabled.
  if (bit32(snap.primary_proc_ctls, CPU_USE_MSR_BITMAPS) &&
      !is_4k_aligned(snap.msr_bitmap_pa)) {
    add(report, ViolationCode::VmcsBitmapPointerMisaligned,
        "MSR bitmap physical address is not 4 KiB aligned");
  }
  if (bit32(snap.primary_proc_ctls, CPU_USE_IO_BITMAPS) &&
      (!is_4k_aligned(snap.io_bitmap_a_pa) ||
       !is_4k_aligned(snap.io_bitmap_b_pa))) {
    add(report, ViolationCode::VmcsBitmapPointerMisaligned,
        "I/O bitmap A/B physical address is not 4 KiB aligned");
  }

  return report;
}

} // namespace hvgate
