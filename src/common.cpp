// SPDX-License-Identifier: MIT
#include "hvgate/hvgate.h"

#include <algorithm>

namespace hvgate {

const char* violation_name(ViolationCode code) noexcept {
  switch (code) {
  case ViolationCode::Ok:
    return "Ok";
  case ViolationCode::VmcsIllegalPinBits:
    return "VmcsIllegalPinBits";
  case ViolationCode::VmcsIllegalPrimaryBits:
    return "VmcsIllegalPrimaryBits";
  case ViolationCode::VmcsIllegalSecondaryBits:
    return "VmcsIllegalSecondaryBits";
  case ViolationCode::VmcsIllegalExitBits:
    return "VmcsIllegalExitBits";
  case ViolationCode::VmcsIllegalEntryBits:
    return "VmcsIllegalEntryBits";
  case ViolationCode::VmcsMissingMandatoryControl:
    return "VmcsMissingMandatoryControl";
  case ViolationCode::VmcsForbiddenControlSet:
    return "VmcsForbiddenControlSet";
  case ViolationCode::VmcsCr0FixedViolation:
    return "VmcsCr0FixedViolation";
  case ViolationCode::VmcsCr4FixedViolation:
    return "VmcsCr4FixedViolation";
  case ViolationCode::VmcsEptpIllegalMemoryType:
    return "VmcsEptpIllegalMemoryType";
  case ViolationCode::VmcsEptpIllegalWalkLength:
    return "VmcsEptpIllegalWalkLength";
  case ViolationCode::VmcsEptpReservedBitSet:
    return "VmcsEptpReservedBitSet";
  case ViolationCode::VmcsEptpAddrBeyondMaxphyaddr:
    return "VmcsEptpAddrBeyondMaxphyaddr";
  case ViolationCode::VmcsVpidOutOfRange:
    return "VmcsVpidOutOfRange";
  case ViolationCode::VmcsBitmapPointerMisaligned:
    return "VmcsBitmapPointerMisaligned";
  case ViolationCode::EptReadFailed:
    return "EptReadFailed";
  case ViolationCode::EptMisconfigWWithoutR:
    return "EptMisconfigWWithoutR";
  case ViolationCode::EptIllegalMemoryType:
    return "EptIllegalMemoryType";
  case ViolationCode::EptReservedBitSet:
    return "EptReservedBitSet";
  case ViolationCode::EptAddrBeyondMaxphyaddr:
    return "EptAddrBeyondMaxphyaddr";
  case ViolationCode::EptProtectedMapping:
    return "EptProtectedMapping";
  case ViolationCode::EptUnauthorizedMmio:
    return "EptUnauthorizedMmio";
  case ViolationCode::EptLargePageCrossesBoundary:
    return "EptLargePageCrossesBoundary";
  case ViolationCode::EptCrossVmWritableAlias:
    return "EptCrossVmWritableAlias";
  case ViolationCode::EptTableDepthExceeded:
    return "EptTableDepthExceeded";
  case ViolationCode::MsrBitmapSizeInvalid:
    return "MsrBitmapSizeInvalid";
  case ViolationCode::MsrWriteNotIntercepted:
    return "MsrWriteNotIntercepted";
  case ViolationCode::MsrReadNotIntercepted:
    return "MsrReadNotIntercepted";
  case ViolationCode::MsrNotCoveredByBitmap:
    return "MsrNotCoveredByBitmap";
  case ViolationCode::IoBitmapSizeInvalid:
    return "IoBitmapSizeInvalid";
  case ViolationCode::IoPortNotIntercepted:
    return "IoPortNotIntercepted";
  }
  return "Unknown";
}

const Violation* Report::find(ViolationCode code) const noexcept {
  for (const Violation& v : violations) {
    if (v.code == code) {
      return &v;
    }
  }
  return nullptr;
}

GatePolicy GatePolicy::strict_default() {
  GatePolicy policy;
  // Host-sensitive MSRs: writes always intercepted, reads intercepted too
  // for LSTAR/SYSENTER_EIP/PAT/EFER because they reveal host layout.
  policy.sensitive_msrs = {
      {MSR_IA32_LSTAR, true, true},
      {MSR_IA32_SYSENTER_EIP, true, true},
      {MSR_IA32_PAT, true, true},
      {MSR_IA32_EFER, true, false},
  };
  // PCI config ports 0xCF8-0xCFF and CMOS 0x70-0x71.
  policy.restricted_ports = {
      {0x0070, 0x0071},
      {0x0CF8, 0x0CFF},
  };
  return policy;
}

void SharedPageRegistry::record_writable(std::uint64_t vm_id,
                                         std::uint64_t frame_hpa) {
  auto it = std::lower_bound(
      owners_.begin(), owners_.end(), frame_hpa,
      [](const std::pair<std::uint64_t, std::uint64_t>& entry,
         std::uint64_t key) { return entry.first < key; });
  if (it != owners_.end() && it->first == frame_hpa) {
    it->second = vm_id; // Re-registration by the same/owner VM.
    return;
  }
  owners_.emplace(it, frame_hpa, vm_id);
}

bool SharedPageRegistry::find_writable_owner(
    std::uint64_t frame_hpa, std::uint64_t* owner_vm_id) const {
  auto it = std::lower_bound(
      owners_.begin(), owners_.end(), frame_hpa,
      [](const std::pair<std::uint64_t, std::uint64_t>& entry,
         std::uint64_t key) { return entry.first < key; });
  if (it != owners_.end() && it->first == frame_hpa) {
    if (owner_vm_id != nullptr) {
      *owner_vm_id = it->second;
    }
    return true;
  }
  return false;
}

} // namespace hvgate
