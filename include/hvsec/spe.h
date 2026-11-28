#pragma once

#include <cstdint>
#include <vector>

#include "hvsec/report.h"

// Static verification of ARM SPE (Statistical Profiling Extension) state for
// multi-tenant hypervisors: prevents EL2 profiling sample leakage and guest
// profiling buffer overruns into host or other-VM memory.
//
// Register layouts follow the ARM Architecture Reference Manual (ARM ARM):
//   MDCR_EL2:      TPMS[14], E2PB[33:32]
//   PMSCR_EL1:     E0SPE[0], E1SPE[1], PA[4], TS[5]
//   PMBLIMITR_EL1: E[0], LIMIT[63:12] (4KB-aligned upper bound)
//   PMBPTR_EL1:    PTR[63:0] (current write pointer)

namespace hvsec::spe {

// Profiling buffer owning Exception level and translation regime.
enum class E2pb : std::uint8_t {
  kEl2Owned = 0,          // Buffer in EL2 (host) address space.
  kReserved = 1,          // Reserved encoding.
  kEl1Stage1 = 2,         // Guest EL1&0 stage-1 translation regime.
  kEl1Stage1And2 = 3,     // Guest EL1&0 stage-1 + stage-2 translation regime.
};

struct MdcrEl2 {
  E2pb e2pb = E2pb::kEl2Owned;
  bool tpms = false;

  static MdcrEl2 from_raw(std::uint64_t raw);
};

struct PmscrEl1 {
  bool e0spe = false;
  bool e1spe = false;
  bool pa = false;  // Physical-address sampling (leaks host PAs if enabled).
  bool ts = false;  // Timestamp sampling.

  static PmscrEl1 from_raw(std::uint64_t raw);
};

struct PmblimitrEl1 {
  bool e = false;          // Profiling buffer enable.
  std::uint64_t limit = 0; // Byte address of the buffer limit (4KB aligned).

  static PmblimitrEl1 from_raw(std::uint64_t raw);
};

struct PmbptrEl1 {
  std::uint64_t ptr = 0;  // Current buffer write pointer (byte address).

  static PmbptrEl1 from_raw(std::uint64_t raw);
};

// Half-open authorized writable IPA range [base, limit) from the guest's
// stage-2 translation tables.
struct IpaRange {
  std::uint64_t base = 0;
  std::uint64_t limit = 0;
};

struct Policy {
  bool allow_guest_spe = false;  // Whether the guest may use SPE at all.
  bool allow_pa_bit = false;     // Whether PMSCR_EL1.PA may be set.
};

struct VmSnapshot {
  std::uint32_t vm_id = 0;
  MdcrEl2 mdcr;
  PmscrEl1 pmscr;
  PmblimitrEl1 limit;
  PmbptrEl1 ptr;
  std::vector<IpaRange> writable_ipa_ranges;  // Stage-2 authorized ranges.
};

// Validates a single VM SPE snapshot against the hypervisor policy.
void validate_vm(const Policy& policy, const VmSnapshot& vm, Report& report);

// One VM switch-out event in a cross-VM context-switch trace.
struct SwitchEvent {
  std::uint32_t vm_id = 0;
  bool psb_csync_done = false;  // PSB CSYNC executed before switch-out.
  PmblimitrEl1 limit_at_switchout;
};

// Validates that profiling was drained (PSB CSYNC) and the buffer disabled
// (PMBLIMITR_EL1.E == 0) before the vCPU was switched out.
void validate_switch_out(const SwitchEvent& event, Report& report);

}  // namespace hvsec::spe
