#include "cgroup_io_scheduler.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>

int main() {
    using namespace cgroup_io;

    HierarchicalIoScheduler scheduler;
    const NodeId latency = scheduler.addChild(scheduler.root(), 100U);
    const NodeId batch = scheduler.addChild(scheduler.root(), 300U);
    const NodeId database = scheduler.addChild(latency, 100U);
    const NodeId backup = scheduler.addChild(batch, 100U);

    IoLimits database_limits;
    database_limits.rbps = 64U * 1024U * 1024U;
    database_limits.riops = 20000U;
    scheduler.setLimits(latency, database_limits);

    IoLimits device;
    device.rbps = 512U * 1024U * 1024U;
    device.wbps = 512U * 1024U * 1024U;
    scheduler.setDeviceLimits(device);

    IoRequest read;
    read.op = IoOp::Read;
    read.bytes = 128U * 1024U;
    read.iops = 1U;
    for (std::size_t i = 0; i < 8U; ++i) {
        read.id = static_cast<std::uint64_t>(i + 1U);
        scheduler.enqueue(database, read);
        scheduler.enqueue(backup, read);
    }

    while (auto dispatch = scheduler.dispatchNext()) {
        std::cout << "t=" << dispatch->admitted_at
                  << "ns node=" << dispatch->node
                  << " bytes=" << dispatch->request.bytes
                  << " delay=" << dispatch->queue_delay() << "ns\n";
    }

    std::map<NodeId, IoRates> demand;
    demand[database].rbps = 1.0e15;
    demand[backup].rbps = 1.0e15;
    IoRates capacity;
    capacity.rbps = 512.0 * 1024.0 * 1024.0;
    const AllocationResult plan =
        scheduler.computeAllocation(capacity, demand);
    std::cout << "planned rx: database="
              << plan.share(database, IoResource::ReadBps)
              << " backup=" << plan.share(backup, IoResource::ReadBps)
              << '\n';
    return 0;
}
