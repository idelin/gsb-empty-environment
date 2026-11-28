// SPDX-License-Identifier: MIT
#include "internal.h"

namespace hvgate {

Report run_prelaunch_gate(const VmcsSnapshot& snap,
                          const VmxCapabilities& caps,
                          const GatePolicy& policy, PhysRead8 read8,
                          const std::uint8_t* msr_bitmap,
                          std::size_t msr_size,
                          const std::uint8_t* io_bitmap,
                          std::size_t io_size,
                          SharedPageRegistry* registry,
                          std::uint64_t vm_id) {
  Report report;

  Report vmcs = audit_vmcs(snap, caps, policy);
  Report ept = audit_ept(snap, caps, policy, read8, registry, vm_id, nullptr);
  Report msr = audit_msr_bitmap(msr_bitmap, msr_size, policy);
  Report io = audit_io_bitmap(io_bitmap, io_size, policy);

  report.violations.reserve(vmcs.violations.size() + ept.violations.size() +
                            msr.violations.size() + io.violations.size());
  for (Report* part : {&vmcs, &ept, &msr, &io}) {
    for (Violation& violation : part->violations) {
      report.violations.push_back(std::move(violation));
    }
  }
  return report;
}

} // namespace hvgate
