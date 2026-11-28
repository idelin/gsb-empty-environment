#include "hvsec/spe.h"

#include <string>

namespace hvsec::spe {

namespace {

constexpr std::uint64_t kPageMask = 0xFFFULL;

// Returns true when the half-open interval [base, limit) is fully covered by
// the union of the authorized writable IPA ranges.
bool range_covered(const std::vector<IpaRange>& ranges, std::uint64_t base,
                   std::uint64_t limit) {
  std::uint64_t cursor = base;
  while (cursor < limit) {
    std::uint64_t extended = cursor;
    for (const IpaRange& range : ranges) {
      if (range.base <= cursor && range.limit > extended) {
        extended = range.limit;
      }
    }
    if (extended == cursor) {
      return false;
    }
    cursor = extended;
  }
  return true;
}

}  // namespace

MdcrEl2 MdcrEl2::from_raw(std::uint64_t raw) {
  MdcrEl2 value;
  value.e2pb = static_cast<E2pb>((raw >> 32) & 0x3ULL);
  value.tpms = ((raw >> 14) & 0x1ULL) != 0;
  return value;
}

PmscrEl1 PmscrEl1::from_raw(std::uint64_t raw) {
  PmscrEl1 value;
  value.e0spe = (raw & 0x1ULL) != 0;
  value.e1spe = ((raw >> 1) & 0x1ULL) != 0;
  value.pa = ((raw >> 4) & 0x1ULL) != 0;
  value.ts = ((raw >> 5) & 0x1ULL) != 0;
  return value;
}

PmblimitrEl1 PmblimitrEl1::from_raw(std::uint64_t raw) {
  PmblimitrEl1 value;
  value.e = (raw & 0x1ULL) != 0;
  value.limit = raw & ~kPageMask;
  return value;
}

PmbptrEl1 PmbptrEl1::from_raw(std::uint64_t raw) {
  PmbptrEl1 value;
  value.ptr = raw;
  return value;
}

void validate_vm(const Policy& policy, const VmSnapshot& vm, Report& report) {
  if (!policy.allow_guest_spe) {
    // (a) Guest SPE forbidden: all SPE accesses must trap to EL2 and the
    // profiling buffer must remain owned by EL2.
    if (!vm.mdcr.tpms) {
      report.add(Code::kSpeTrapMissing, Severity::kError, vm.vm_id,
                 "MDCR_EL2.TPMS=0: guest SPE accesses not trapped to EL2");
    }
    if (vm.mdcr.e2pb != E2pb::kEl2Owned) {
      report.add(Code::kSpeE2pbNotEl2WhenDenied, Severity::kError, vm.vm_id,
                 "MDCR_EL2.E2PB!=0b00 while guest SPE is policy-denied");
    }
  } else {
    // (b) Guest SPE allowed: the buffer must live in the guest's own
    // translation regime, never in the EL2 (host) address space.
    if (vm.mdcr.e2pb == E2pb::kEl2Owned) {
      report.add(Code::kSpeE2pbHostOwned, Severity::kError, vm.vm_id,
                 "MDCR_EL2.E2PB=0b00: guest profiling buffer would target "
                 "the EL2 host address space");
    } else if (vm.mdcr.e2pb == E2pb::kReserved) {
      report.add(Code::kSpeE2pbReserved, Severity::kError, vm.vm_id,
                 "MDCR_EL2.E2PB=0b01: reserved encoding");
    }
    if (vm.limit.e) {
      if ((vm.limit.limit & kPageMask) != 0) {
        report.add(Code::kSpeBufferLimitMisaligned, Severity::kError,
                   vm.vm_id,
                   "PMBLIMITR_EL1.LIMIT not 4KB aligned");
      }
      if (vm.ptr.ptr >= vm.limit.limit) {
        report.add(Code::kSpeBufferPtrOutOfBounds, Severity::kError, vm.vm_id,
                   "PMBPTR_EL1=" + std::to_string(vm.ptr.ptr) +
                       " >= PMBLIMITR_EL1.LIMIT=" +
                       std::to_string(vm.limit.limit));
      } else if (!range_covered(vm.writable_ipa_ranges, vm.ptr.ptr,
                                vm.limit.limit)) {
        report.add(Code::kSpeBufferOutsideAuthorizedRange, Severity::kError,
                   vm.vm_id,
                   "profiling buffer [PMBPTR_EL1, LIMIT) escapes the "
                   "authorized writable IPA ranges");
      }
    }
  }
  // (c) Physical-address sampling leaks host physical addresses to the
  // guest unless the policy explicitly authorizes it.
  if (vm.pmscr.pa && !policy.allow_pa_bit) {
    report.add(Code::kSpePhysicalAddressLeak, Severity::kError, vm.vm_id,
               "PMSCR_EL1.PA=1: unauthorized physical-address sampling");
  }
}

void validate_switch_out(const SwitchEvent& event, Report& report) {
  if (!event.psb_csync_done) {
    report.add(Code::kSpePsbCsyncMissing, Severity::kError, event.vm_id,
               "PSB CSYNC not executed before switch-out: pending profiling "
               "records may land in the next VM's buffer");
  }
  if (event.limit_at_switchout.e) {
    report.add(Code::kSpeBufferEnabledOnSwitchOut, Severity::kError,
               event.vm_id,
               "PMBLIMITR_EL1.E=1 at switch-out: profiling buffer left "
               "enabled across VM switch");
  }
}

}  // namespace hvsec::spe
