#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "hvsec/report.h"

// Static verification of ARM MPAM (Memory System Resource Partitioning and
// Monitoring) EL2 virtualization state for multi-tenant hypervisors.
//
// Register layouts follow the ARM Architecture Reference Manual (ARM ARM):
//   MPAMIDR_EL1:  PARTID_MAX[15:0], PMG_MAX[23:16], HAS_HCR[32]
//   MPAMHCR_EL2:  EL0_VPMEN[0], EL1_VPMEN[1], TRAP_MPAMIDR_EL1[8]
//   MPAMVPMV_EL2: 32-bit valid bitmap for virtual PARTID slots 0..31
//   MPAMVPM0..7_EL2: each 64-bit register carries 4 x 16-bit PhyPARTID slots
//   MPAM1_EL1:    PARTID_I[15:0], PARTID_D[31:16], PMG_I[39:32], PMG_D[47:40]

namespace hvsec::mpam {

struct MpamIdrEl1 {
  std::uint16_t partid_max = 0;
  std::uint8_t pmg_max = 0;
  bool has_hcr = false;

  static MpamIdrEl1 from_raw(std::uint64_t raw);
};

struct MpamhcrEl2 {
  bool el0_vpmen = false;
  bool el1_vpmen = false;
  bool trap_mpamidr_el1 = false;

  static MpamhcrEl2 from_raw(std::uint64_t raw);
};

struct Mpam1El1 {
  std::uint16_t partid_i = 0;
  std::uint16_t partid_d = 0;
  std::uint8_t pmg_i = 0;
  std::uint8_t pmg_d = 0;

  static Mpam1El1 from_raw(std::uint64_t raw);
};

// Snapshot of the virtual-to-physical PARTID mapping table of one vCPU.
struct VpmSnapshot {
  static constexpr std::size_t kMaxSlots = 32;
  static constexpr std::size_t kSlotsPerReg = 4;

  std::uint32_t vpmv = 0;                 // MPAMVPMV_EL2 valid bitmap.
  std::array<std::uint64_t, 8> vpm{};     // MPAMVPM0..7_EL2.

  bool slot_valid(std::size_t slot) const;
  std::uint16_t slot_phy_partid(std::size_t slot) const;
};

struct HostInfo {
  MpamIdrEl1 idr;
  std::uint16_t reserved_partid = 0;  // PARTID reserved for the host.
};

struct Policy {
  bool require_trap_mpamidr = true;
};

struct VmSnapshot {
  std::uint32_t vm_id = 0;
  std::uint32_t tenant_id = 0;
  MpamhcrEl2 hcr;
  VpmSnapshot vpm;
  Mpam1El1 mpam1;
};

// Validates a single VM snapshot against the host capabilities and policy.
void validate_vm(const HostInfo& host, const Policy& policy,
                 const VmSnapshot& vm, Report& report);

// Validates every VM snapshot and additionally enforces that the physical
// PARTID sets of mutually exclusive tenants are strictly disjoint.
void validate_isolation(const HostInfo& host, const Policy& policy,
                        const std::vector<VmSnapshot>& vms, Report& report);

}  // namespace hvsec::mpam
