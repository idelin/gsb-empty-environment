// SPDX-License-Identifier: MIT
//
// Minimal target-side integration sketch: two cluster nodes register,
// reserve, fence each other with PREEMPT AND ABORT, and gate READ/WRITE
// commands through the reservation.

#include "scsi/pr.h"

#include <cstdio>

int main() {
    using namespace scsi_pr;

    PersistentReservation lun;
    const ITNexusId node_a{1, 1};
    const ITNexusId node_b{2, 1};

    PrOutRequest reg_a;
    reg_a.action = PrOutAction::REGISTER;
    reg_a.service_action_key = 0xAAAA;
    PrOutRequest reg_b;
    reg_b.action = PrOutAction::REGISTER;
    reg_b.service_action_key = 0xBBBB;

    if (lun.pr_out(node_a, reg_a) != PrStatus::SUCCESS ||
        lun.pr_out(node_b, reg_b) != PrStatus::SUCCESS) {
        return 1;
    }

    PrOutRequest reserve;
    reserve.action = PrOutAction::RESERVE;
    reserve.type = PrType::EXCLUSIVE_ACCESS_ALL_REG;
    if (lun.pr_out(node_a, reserve) != PrStatus::SUCCESS) {
        return 1;
    }

    const ITNexusId stray{3, 1};
    std::printf("stray write status: 0x%02X\n",
                to_scsi_status(lun.check_access(stray, PrAccess::WRITE)));

    lun.task_begin(node_b, 42);

    PrOutRequest fence;
    fence.action = PrOutAction::PREEMPT_AND_ABORT;
    fence.reservation_key = 0xAAAA;
    fence.service_action_key = 0;  // remove every other registrant
    fence.type = PrType::EXCLUSIVE_ACCESS_ALL_REG;
    const PrStatus fence_status = lun.pr_out(node_a, fence);

    const bool aborted = lun.task_aborted(node_b, 42);
    std::printf("fence status: 0x%02X, generation: %u, task 42 aborted: %d\n",
                to_scsi_status(fence_status), lun.generation(),
                aborted ? 1 : 0);
    return fence_status == PrStatus::SUCCESS && aborted ? 0 : 1;
}
