// Minimal embedding example: register an MR, admit a legitimate remote Write,
// then reject a cross-PD attempt that steals the R_Key.

#include "rdma_guard/rdma_guard.hpp"

#include <cstdint>
#include <iostream>

using namespace rdma_guard;

int main() {
    AccessController guard;

    const uint32_t pd = guard.create_protection_domain().value();
    const uint32_t qp = guard.create_queue_pair(pd).value();

    const MrInfo mr = guard.register_memory_region(MrRegistration{
        pd,
        /*virtual_address=*/0x100000,
        /*length=*/1u << 20,
        Access::LocalWrite | Access::RemoteRead | Access::RemoteWrite |
            Access::RemoteAtomic,
    }).value();

    const RemoteRequest legitimate{
        qp, mr.key, /*address=*/0x100100, /*length=*/64};
    std::cout << "legitimate RDMA Write: "
              << status_message(guard.validate_remote_operation(
                     legitimate, RemoteOperation::Write))
              << '\n';

    // A remote damaged node is in a different tenant PD and only knows the
    // (possibly guessed/leaked) R_Key.
    const uint32_t attacker_pd = guard.create_protection_domain().value();
    const uint32_t attacker_qp = guard.create_queue_pair(attacker_pd).value();
    const RemoteRequest attack{
        attacker_qp, mr.key, /*address=*/0x100100, /*length=*/64};
    const Status verdict =
        guard.validate_remote_operation(attack, RemoteOperation::Write);
    std::cout << "cross-tenant R_Key reuse: " << status_message(verdict)
              << '\n';

    return verdict == Status::PdMismatch ? 0 : 1;
}
