#include "hvsec/mpam.h"

#include <map>
#include <set>
#include <string>

namespace hvsec::mpam {

namespace {

constexpr std::uint64_t kMask16 = 0xFFFFULL;
constexpr std::uint64_t kMask8 = 0xFFULL;
constexpr unsigned kBitsPerSlot = 16;

std::string slot_msg(const char* prefix, std::size_t slot, std::uint16_t phy) {
  return std::string(prefix) + " slot=" + std::to_string(slot) +
         " phy_partid=" + std::to_string(phy);
}

}  // namespace

MpamIdrEl1 MpamIdrEl1::from_raw(std::uint64_t raw) {
  MpamIdrEl1 value;
  value.partid_max = static_cast<std::uint16_t>(raw & kMask16);
  value.pmg_max = static_cast<std::uint8_t>((raw >> 16) & kMask8);
  value.has_hcr = ((raw >> 32) & 0x1ULL) != 0;
  return value;
}

MpamhcrEl2 MpamhcrEl2::from_raw(std::uint64_t raw) {
  MpamhcrEl2 value;
  value.el0_vpmen = (raw & 0x1ULL) != 0;
  value.el1_vpmen = ((raw >> 1) & 0x1ULL) != 0;
  value.trap_mpamidr_el1 = ((raw >> 8) & 0x1ULL) != 0;
  return value;
}

Mpam1El1 Mpam1El1::from_raw(std::uint64_t raw) {
  Mpam1El1 value;
  value.partid_i = static_cast<std::uint16_t>(raw & kMask16);
  value.partid_d = static_cast<std::uint16_t>((raw >> 16) & kMask16);
  value.pmg_i = static_cast<std::uint8_t>((raw >> 32) & kMask8);
  value.pmg_d = static_cast<std::uint8_t>((raw >> 40) & kMask8);
  return value;
}

bool VpmSnapshot::slot_valid(std::size_t slot) const {
  if (slot >= kMaxSlots) {
    return false;
  }
  return (vpmv & (std::uint32_t{1} << slot)) != 0;
}

std::uint16_t VpmSnapshot::slot_phy_partid(std::size_t slot) const {
  const std::size_t reg = slot / kSlotsPerReg;
  const unsigned shift =
      static_cast<unsigned>(slot % kSlotsPerReg) * kBitsPerSlot;
  return static_cast<std::uint16_t>((vpm[reg] >> shift) & kMask16);
}

void validate_vm(const HostInfo& host, const Policy& policy,
                 const VmSnapshot& vm, Report& report) {
  if (!host.idr.has_hcr) {
    report.add(Code::kMpamHcrUnsupported, Severity::kWarning, vm.vm_id,
               "MPAMIDR_EL1.HAS_HCR=0: virtual PARTID mapping unsupported");
  }
  // (a) Virtual-to-physical PARTID remapping must be enabled for both EL0
  // and EL1; guests must never use physical PARTIDs directly.
  if (!vm.hcr.el0_vpmen) {
    report.add(Code::kMpamEl0VpmenDisabled, Severity::kError, vm.vm_id,
               "MPAMHCR_EL2.EL0_VPMEN=0: EL0 uses physical PARTID directly");
  }
  if (!vm.hcr.el1_vpmen) {
    report.add(Code::kMpamEl1VpmenDisabled, Severity::kError, vm.vm_id,
               "MPAMHCR_EL2.EL1_VPMEN=0: EL1 uses physical PARTID directly");
  }
  if (policy.require_trap_mpamidr && !vm.hcr.trap_mpamidr_el1) {
    report.add(Code::kMpamIdrTrapMissing, Severity::kError, vm.vm_id,
               "MPAMHCR_EL2.TRAP_MPAMIDR_EL1=0: guest can read host MPAMIDR");
  }
  // (b) Every valid mapping slot must target an in-range, non-reserved
  // physical PARTID.
  for (std::size_t slot = 0; slot < VpmSnapshot::kMaxSlots; ++slot) {
    if (!vm.vpm.slot_valid(slot)) {
      continue;
    }
    const std::uint16_t phy = vm.vpm.slot_phy_partid(slot);
    if (phy > host.idr.partid_max) {
      report.add(Code::kMpamPhyPartidOutOfRange, Severity::kError, vm.vm_id,
                 slot_msg("PhyPARTID exceeds PARTID_MAX", slot, phy));
    }
    if (phy == host.reserved_partid) {
      report.add(Code::kMpamPhyPartidReserved, Severity::kError, vm.vm_id,
                 slot_msg("PhyPARTID maps to host-reserved PARTID", slot,
                          phy));
    }
  }
  // (c) Guest MPAM1_EL1 PARTID_I/PARTID_D must reference valid slots of the
  // MPAMVPMV_EL2 bitmap; PMGs must not exceed PMG_MAX.
  if (!vm.vpm.slot_valid(vm.mpam1.partid_i)) {
    report.add(Code::kMpamGuestPartidUnmapped, Severity::kError, vm.vm_id,
               "MPAM1_EL1.PARTID_I=" + std::to_string(vm.mpam1.partid_i) +
                   " not present in MPAMVPMV_EL2 valid bitmap");
  }
  if (!vm.vpm.slot_valid(vm.mpam1.partid_d)) {
    report.add(Code::kMpamGuestPartidUnmapped, Severity::kError, vm.vm_id,
               "MPAM1_EL1.PARTID_D=" + std::to_string(vm.mpam1.partid_d) +
                   " not present in MPAMVPMV_EL2 valid bitmap");
  }
  if (vm.mpam1.pmg_i > host.idr.pmg_max) {
    report.add(Code::kMpamPmgOutOfRange, Severity::kError, vm.vm_id,
               "MPAM1_EL1.PMG_I exceeds PMG_MAX");
  }
  if (vm.mpam1.pmg_d > host.idr.pmg_max) {
    report.add(Code::kMpamPmgOutOfRange, Severity::kError, vm.vm_id,
               "MPAM1_EL1.PMG_D exceeds PMG_MAX");
  }
}

void validate_isolation(const HostInfo& host, const Policy& policy,
                        const std::vector<VmSnapshot>& vms, Report& report) {
  for (const VmSnapshot& vm : vms) {
    validate_vm(host, policy, vm, report);
  }
  // Physical PARTIDs of mutually exclusive tenants must be disjoint: sharing
  // a physical PARTID across tenants would share an LLC cache partition and
  // enable Prime+Probe cross-tenant side channels.
  std::map<std::uint16_t, std::uint32_t> phy_owner_tenant;
  for (const VmSnapshot& vm : vms) {
    std::set<std::uint16_t> seen_in_vm;
    for (std::size_t slot = 0; slot < VpmSnapshot::kMaxSlots; ++slot) {
      if (!vm.vpm.slot_valid(slot)) {
        continue;
      }
      const std::uint16_t phy = vm.vpm.slot_phy_partid(slot);
      if (!seen_in_vm.insert(phy).second) {
        continue;
      }
      const auto [it, inserted] =
          phy_owner_tenant.emplace(phy, vm.tenant_id);
      if (!inserted && it->second != vm.tenant_id) {
        report.add(Code::kMpamCrossTenantSharing, Severity::kError, vm.vm_id,
                   "PhyPARTID=" + std::to_string(phy) +
                       " shared with another tenant (tenant=" +
                       std::to_string(it->second) +
                       "): cross-tenant LLC side channel");
      }
    }
  }
}

}  // namespace hvsec::mpam
