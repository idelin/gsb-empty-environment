#include <cstdint>
#include <cstdio>
#include <vector>

#include "rdma_sim/rdma_sim.hpp"

using namespace rdma_sim;

int main() {
    AddressSpace address_space;
    MmuNotifier notifier;
    Device device(address_space, notifier);

    std::uint64_t addr = 0;
    if (address_space.allocate(4U * kPageSize, addr) != SimStatus::kSuccess) {
        return 1;
    }

    auto odp = device.register_mr(
        addr, 4U * kPageSize,
        Access::kLocalWrite | Access::kRemoteRead, MrMode::kOdp);
    if (!odp.ok()) {
        return 1;
    }

    std::vector<std::uint8_t> payload(2U * kPageSize);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<std::uint8_t>(i);
    }
    std::vector<Sge> sgl = {
        Sge{addr + kPageSize - 16U, kPageSize, odp.value.lkey},
        Sge{addr + (2U * kPageSize) - 16U, kPageSize, odp.value.lkey}};
    SimStatus status = device.dma_write(sgl, payload.data());
    std::printf("DMA write: %s, faults=%llu, stomps=%llu\n",
                status_name(status),
                static_cast<unsigned long long>(
                    device.stats().page_faults),
                static_cast<unsigned long long>(
                    device.stats().stale_stomps));

    auto srq = device.create_srq(Srq::Config{16U, 4U});
    auto qp = device.create_qp(srq.value);
    Srq* queue = device.get_srq(srq.value);
    for (std::uint32_t i = 0; i < 5U; ++i) {
        queue->post_recv(Wqe{i, {}});
    }
    while (device.qp_recv_consume(qp.value).ok()) {
    }
    EventMsg event{};
    if (queue->poll_event(event)) {
        std::printf("SRQ limit event on SRQ %u\n", event.srq_num);
    }
    return 0;
}
