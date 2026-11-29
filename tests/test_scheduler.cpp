#include "cgroup_io_scheduler.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <vector>

namespace {

using cgroup_io::AllocationResult;
using cgroup_io::CostMetric;
using cgroup_io::Dispatch;
using cgroup_io::HierarchicalIoScheduler;
using cgroup_io::IoLimits;
using cgroup_io::IoOp;
using cgroup_io::IoRates;
using cgroup_io::IoRequest;
using cgroup_io::IoResource;
using cgroup_io::Nanoseconds;
using cgroup_io::NodeId;

int failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        std::cerr << file << ':' << line << " CHECK failed: " << expression
                  << '\n';
        ++failures;
    }
}

void checkNear(double actual, double expected, double tolerance,
               const char* expression, const char* file, int line) {
    if (!(std::fabs(actual - expected) <= tolerance)) {
        std::cerr << file << ':' << line << " CHECK_NEAR failed: "
                  << expression << " actual=" << actual
                  << " expected=" << expected << " tolerance=" << tolerance
                  << '\n';
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)
#define CHECK_NEAR(actual, expected, tolerance) \
    checkNear((actual), (expected), (tolerance), #actual, __FILE__, __LINE__)

IoRates saturatedDemand() {
    IoRates demand;
    demand.rbps = 1.0e15;
    demand.wbps = 1.0e15;
    demand.riops = 1.0e12;
    demand.wiops = 1.0e12;
    return demand;
}

void setDemand(std::map<NodeId, IoRates>& demand, NodeId node) {
    demand[node] = saturatedDemand();
}

void testThreeLevelWeightConvergence() {
    HierarchicalIoScheduler scheduler;
    const NodeId g1 = scheduler.addChild(scheduler.root(), 1U);
    const NodeId g2 = scheduler.addChild(scheduler.root(), 3U);
    const NodeId a = scheduler.addChild(g1, 1U);
    const NodeId b = scheduler.addChild(g1, 3U);
    const NodeId c = scheduler.addChild(g2, 1U);
    const NodeId d = scheduler.addChild(g2, 1U);

    std::map<NodeId, IoRates> demand;
    setDemand(demand, a);
    setDemand(demand, b);
    setDemand(demand, c);
    setDemand(demand, d);

    IoRates capacity;
    capacity.rbps = 16000.0;
    capacity.wbps = 16000.0;
    capacity.riops = 16000.0;
    capacity.wiops = 16000.0;

    const AllocationResult plan =
        scheduler.computeAllocation(capacity, demand);
    CHECK(plan.fully_utilized);
    CHECK_NEAR(plan.share(g1, IoResource::ReadBps), 4000.0, 1.0e-6);
    CHECK_NEAR(plan.share(g2, IoResource::ReadBps), 12000.0, 1.0e-6);
    CHECK_NEAR(plan.share(a, IoResource::ReadBps), 1000.0, 1.0e-6);
    CHECK_NEAR(plan.share(b, IoResource::ReadBps), 3000.0, 1.0e-6);
    CHECK_NEAR(plan.share(c, IoResource::ReadBps), 6000.0, 1.0e-6);
    CHECK_NEAR(plan.share(d, IoResource::ReadBps), 6000.0, 1.0e-6);
    CHECK_NEAR(plan.share(a, IoResource::ReadIops), 1000.0, 1.0e-6);
    CHECK_NEAR(plan.share(c, IoResource::WriteIops), 6000.0, 1.0e-6);
    CHECK_NEAR(plan.unused.rbps, 0.0, 1.0e-6);

    constexpr std::size_t perLeaf = 40000U;
    constexpr std::size_t prefix = 16000U;
    for (std::size_t i = 0; i < perLeaf; ++i) {
        IoRequest request;
        request.id = static_cast<std::uint64_t>(i);
        request.bytes = 1U;
        request.iops = 1U;
        CHECK(scheduler.enqueue(a, request));
        CHECK(scheduler.enqueue(b, request));
        CHECK(scheduler.enqueue(c, request));
        CHECK(scheduler.enqueue(d, request));
    }

    std::map<NodeId, std::size_t> counts;
    for (std::size_t i = 0; i < prefix; ++i) {
        const auto dispatch = scheduler.tryDispatch(0);
        CHECK(dispatch.has_value());
        if (!dispatch.has_value()) {
            break;
        }
        ++counts[dispatch->node];
    }
    CHECK_NEAR(static_cast<double>(counts[a]), 1000.0, 30.0);
    CHECK_NEAR(static_cast<double>(counts[b]), 3000.0, 60.0);
    CHECK_NEAR(static_cast<double>(counts[c]), 6000.0, 80.0);
    CHECK_NEAR(static_cast<double>(counts[d]), 6000.0, 80.0);
}

void testDonationAndCaps() {
    HierarchicalIoScheduler scheduler;
    const NodeId group_a = scheduler.addChild(scheduler.root(), 1U);
    const NodeId group_b = scheduler.addChild(scheduler.root(), 1U);
    const NodeId a1 = scheduler.addChild(group_a, 1U);
    const NodeId a2 = scheduler.addChild(group_a, 1U);
    const NodeId b1 = scheduler.addChild(group_b, 1U);

    std::map<NodeId, IoRates> demand;
    setDemand(demand, a1);
    setDemand(demand, a2);
    setDemand(demand, b1);

    IoRates capacity;
    capacity.rbps = 1000.0;
    capacity.riops = 1000.0;

    AllocationResult plan = scheduler.computeAllocation(capacity, demand);
    CHECK_NEAR(plan.share(a1, IoResource::ReadBps), 250.0, 1.0e-6);
    CHECK_NEAR(plan.share(a2, IoResource::ReadBps), 250.0, 1.0e-6);
    CHECK_NEAR(plan.share(b1, IoResource::ReadBps), 500.0, 1.0e-6);

    IoLimits cap_a;
    cap_a.rbps = 100U;
    CHECK(scheduler.setLimits(group_a, cap_a));
    plan = scheduler.computeAllocation(capacity, demand);
    CHECK_NEAR(plan.share(group_a, IoResource::ReadBps), 100.0, 1.0e-6);
    CHECK_NEAR(plan.share(a1, IoResource::ReadBps), 50.0, 1.0e-6);
    CHECK_NEAR(plan.share(a2, IoResource::ReadBps), 50.0, 1.0e-6);
    CHECK_NEAR(plan.share(b1, IoResource::ReadBps), 900.0, 1.0e-6);

    IoLimits cap_a2;
    cap_a2.rbps = 20U;
    CHECK(scheduler.setLimits(a2, cap_a2));
    plan = scheduler.computeAllocation(capacity, demand);
    CHECK_NEAR(plan.share(a1, IoResource::ReadBps), 80.0, 1.0e-6);
    CHECK_NEAR(plan.share(a2, IoResource::ReadBps), 20.0, 1.0e-6);
    CHECK_NEAR(plan.share(b1, IoResource::ReadBps), 900.0, 1.0e-6);

    IoLimits cap_a1;
    cap_a1.rbps = 20U;
    CHECK(scheduler.setLimits(a1, cap_a1));
    plan = scheduler.computeAllocation(capacity, demand);
    CHECK_NEAR(plan.share(group_a, IoResource::ReadBps), 40.0, 1.0e-6);
    CHECK_NEAR(plan.share(a1, IoResource::ReadBps), 20.0, 1.0e-6);
    CHECK_NEAR(plan.share(a2, IoResource::ReadBps), 20.0, 1.0e-6);
    CHECK_NEAR(plan.share(b1, IoResource::ReadBps), 960.0, 1.0e-6);

    CHECK(scheduler.setLimits(group_a, IoLimits{}));
    plan = scheduler.computeAllocation(capacity, demand);
    CHECK_NEAR(plan.share(group_a, IoResource::ReadBps), 40.0, 1.0e-6);
    CHECK_NEAR(plan.share(b1, IoResource::ReadBps), 960.0, 1.0e-6);
    CHECK_NEAR(plan.unused.rbps, 0.0, 1.0e-6);

    IoLimits cap_b;
    cap_b.rbps = 200U;
    CHECK(scheduler.setLimits(group_b, cap_b));
    plan = scheduler.computeAllocation(capacity, demand);
    CHECK_NEAR(plan.share(group_a, IoResource::ReadBps), 40.0, 1.0e-6);
    CHECK_NEAR(plan.share(group_b, IoResource::ReadBps), 200.0, 1.0e-6);
    CHECK_NEAR(plan.unused.rbps, 760.0, 1.0e-6);
    CHECK(!plan.fully_utilized);

    std::map<NodeId, IoRates> limited_demand = demand;
    limited_demand[b1].rbps = 300.0;
    CHECK(scheduler.setLimits(group_b, IoLimits{}));
    CHECK(scheduler.setLimits(a1, IoLimits{}));
    CHECK(scheduler.setLimits(a2, IoLimits{}));
    plan = scheduler.computeAllocation(capacity, limited_demand);
    CHECK_NEAR(plan.share(group_a, IoResource::ReadBps), 700.0, 1.0e-6);
    CHECK_NEAR(plan.share(b1, IoResource::ReadBps), 300.0, 1.0e-6);
    CHECK_NEAR(plan.unused.rbps, 0.0, 1.0e-6);

    IoLimits cap_a_iops;
    cap_a_iops.rbps = 100U;
    cap_a_iops.riops = 100U;
    CHECK(scheduler.setLimits(group_a, cap_a_iops));
    plan = scheduler.computeAllocation(capacity, demand);
    CHECK_NEAR(plan.share(group_a, IoResource::ReadBps), 100.0, 1.0e-6);
    CHECK_NEAR(plan.share(group_b, IoResource::ReadBps), 900.0, 1.0e-6);
    CHECK_NEAR(plan.share(group_a, IoResource::ReadIops), 100.0, 1.0e-6);
    CHECK_NEAR(plan.share(group_b, IoResource::ReadIops), 900.0, 1.0e-6);

    CHECK(scheduler.setLimits(group_a, IoLimits{}));
    std::map<NodeId, IoRates> low_demand;
    low_demand[a1].rbps = 100.0;
    low_demand[b1].rbps = 100.0;
    plan = scheduler.computeAllocation(capacity, low_demand);
    CHECK_NEAR(plan.share(a1, IoResource::ReadBps), 100.0, 1.0e-6);
    CHECK_NEAR(plan.share(b1, IoResource::ReadBps), 100.0, 1.0e-6);
    CHECK_NEAR(plan.unused.rbps, 800.0, 1.0e-6);
    CHECK(!plan.fully_utilized);
}

void testAncestorLimitsAndFourDimensions() {
    {
        HierarchicalIoScheduler scheduler;
        const NodeId parent = scheduler.addChild(scheduler.root(), 1U);
        const NodeId child = scheduler.addChild(parent, 1U);

        IoLimits parent_limits;
        parent_limits.rbps = 1000U;
        CHECK(scheduler.setLimits(parent, parent_limits));

        IoLimits child_limits;
        child_limits.rbps = 5000U;
        CHECK(scheduler.setLimits(child, child_limits));

        IoRequest request;
        request.op = IoOp::Read;
        request.bytes = 1500U;
        request.iops = 1U;
        CHECK(scheduler.enqueue(child, request));

        CHECK(scheduler.nextEligibleTime() == 500'000'000LL);
        const auto first = scheduler.dispatchNext();
        CHECK(first.has_value());
        if (first.has_value()) {
            CHECK(first->admitted_at == 500'000'000LL);
        }
        CHECK(scheduler.pending() == 0U);
    }

    {
        HierarchicalIoScheduler scheduler;
        const NodeId parent = scheduler.addChild(scheduler.root(), 1U);
        const NodeId child1 = scheduler.addChild(parent, 1U);
        const NodeId child2 = scheduler.addChild(parent, 1U);

        IoLimits limits;
        limits.rbps = 1000U;
        CHECK(scheduler.setLimits(parent, limits));

        IoRequest request;
        request.op = IoOp::Read;
        request.bytes = 1000U;
        request.iops = 1U;
        CHECK(scheduler.enqueue(child1, request));
        CHECK(scheduler.enqueue(child2, request));

        const auto first = scheduler.dispatchNext();
        CHECK(first.has_value());
        if (first.has_value()) {
            CHECK(first->admitted_at == 0);
        }
        const auto second = scheduler.dispatchNext();
        CHECK(second.has_value());
        if (second.has_value()) {
            CHECK(second->admitted_at == 1'000'000'000LL);
        }
    }

    {
        HierarchicalIoScheduler scheduler;
        const NodeId parent = scheduler.addChild(scheduler.root(), 1U);
        const NodeId child = scheduler.addChild(parent, 1U);

        IoLimits root_limits;
        root_limits.rbps = 200U;
        CHECK(scheduler.setLimits(scheduler.root(), root_limits));
        IoLimits parent_limits;
        parent_limits.rbps = 5000U;
        CHECK(scheduler.setLimits(parent, parent_limits));
        IoLimits child_limits;
        child_limits.rbps = 500U;
        CHECK(scheduler.setLimits(child, child_limits));

        IoRequest request;
        request.op = IoOp::Read;
        request.bytes = 1000U;
        request.iops = 1U;
        CHECK(scheduler.enqueue(child, request));
        CHECK(scheduler.nextEligibleTime() == 4'000'000'000LL);
        const auto dispatch = scheduler.dispatchNext();
        CHECK(dispatch.has_value());
        if (dispatch.has_value()) {
            CHECK(dispatch->admitted_at == 4'000'000'000LL);
        }
    }

    {
        HierarchicalIoScheduler scheduler;
        IoLimits limits;
        limits.rbps = 1000U;
        limits.wbps = 1000U;
        limits.riops = 100U;
        limits.wiops = 100U;
        CHECK(scheduler.setLimits(scheduler.root(), limits));

        IoRequest read;
        read.op = IoOp::Read;
        read.bytes = 1000U;
        read.iops = 100U;
        CHECK(scheduler.enqueue(scheduler.root(), read));

        IoRequest read_tiny = read;
        read_tiny.bytes = 1U;
        read_tiny.iops = 1U;
        CHECK(scheduler.enqueue(scheduler.root(), read_tiny));

        IoRequest write;
        write.op = IoOp::Write;
        write.bytes = 1000U;
        write.iops = 100U;
        CHECK(scheduler.enqueue(scheduler.root(), write));

        IoRequest write_tiny = write;
        write_tiny.bytes = 1U;
        write_tiny.iops = 1U;
        CHECK(scheduler.enqueue(scheduler.root(), write_tiny));

        const std::vector<Dispatch> dispatches =
            scheduler.runUntil(100'000'000LL);
        CHECK(dispatches.size() == 4U);
        if (dispatches.size() == 4U) {
            CHECK(dispatches[0].admitted_at == 0);
            CHECK(dispatches[1].admitted_at == 10'000'000LL);
            CHECK(dispatches[2].admitted_at == 10'000'000LL);
            CHECK(dispatches[3].admitted_at == 20'000'000LL);
        }
    }
}

void testIdleSubtreeYields() {
    HierarchicalIoScheduler scheduler;
    const NodeId group_a = scheduler.addChild(scheduler.root(), 1U);
    const NodeId group_b = scheduler.addChild(scheduler.root(), 1U);
    const NodeId a1 = scheduler.addChild(group_a, 1U);
    const NodeId b1 = scheduler.addChild(group_b, 1U);

    std::map<NodeId, IoRates> demand;
    demand[b1].rbps = 1.0e15;
    IoRates capacity;
    capacity.rbps = 1000.0;

    AllocationResult plan = scheduler.computeAllocation(capacity, demand);
    CHECK_NEAR(plan.share(a1, IoResource::ReadBps), 0.0, 1.0e-9);
    CHECK_NEAR(plan.share(b1, IoResource::ReadBps), 1000.0, 1.0e-6);
    CHECK_NEAR(plan.unused.rbps, 0.0, 1.0e-6);
    CHECK(!scheduler.isActive(group_a));

    IoRequest request;
    request.op = IoOp::Read;
    request.bytes = 64U;
    request.iops = 1U;
    for (std::size_t i = 0; i < 100U; ++i) {
        CHECK(scheduler.enqueue(b1, request));
    }
    std::size_t dispatched = 0U;
    while (scheduler.pending() > 0U) {
        const auto item = scheduler.dispatchNext();
        CHECK(item.has_value());
        if (!item.has_value()) {
            break;
        }
        CHECK(item->admitted_at == 0);
        ++dispatched;
    }
    CHECK(dispatched == 100U);

    demand[a1].rbps = 1.0e15;
    plan = scheduler.computeAllocation(capacity, demand);
    CHECK_NEAR(plan.share(a1, IoResource::ReadBps), 500.0, 1.0e-6);
    CHECK_NEAR(plan.share(b1, IoResource::ReadBps), 500.0, 1.0e-6);
}

void testSchedulerDonationWithDeviceCapacity() {
    {
        HierarchicalIoScheduler scheduler;
        const NodeId group_a = scheduler.addChild(scheduler.root(), 1U);
        const NodeId group_b = scheduler.addChild(scheduler.root(), 1U);

        IoLimits cap_a;
        cap_a.rbps = 100U;
        CHECK(scheduler.setLimits(group_a, cap_a));

        IoLimits device;
        device.rbps = 1000U;
        scheduler.setDeviceLimits(device);

        IoRequest request;
        request.op = IoOp::Read;
        request.bytes = 100U;
        request.iops = 1U;
        for (std::size_t i = 0; i < 2000U; ++i) {
            CHECK(scheduler.enqueue(group_a, request));
            CHECK(scheduler.enqueue(group_b, request));
        }

        const std::vector<Dispatch> dispatches =
            scheduler.runUntil(10'000'000'000LL);
        std::size_t a_count = 0U;
        std::size_t b_count = 0U;
        for (const Dispatch& dispatch : dispatches) {
            if (dispatch.node == group_a) {
                ++a_count;
            } else if (dispatch.node == group_b) {
                ++b_count;
            }
        }
        CHECK(a_count >= 9U && a_count <= 12U);
        CHECK(b_count >= 96U && b_count <= 101U);
        CHECK(dispatches.size() == a_count + b_count);
    }

    {
        HierarchicalIoScheduler scheduler;
        const NodeId idle_group =
            scheduler.addChild(scheduler.root(), 10U);
        const NodeId busy_group =
            scheduler.addChild(scheduler.root(), 1U);

        IoLimits device;
        device.rbps = 1000U;
        scheduler.setDeviceLimits(device);

        IoRequest request;
        request.op = IoOp::Read;
        request.bytes = 100U;
        request.iops = 1U;
        for (std::size_t i = 0; i < 200U; ++i) {
            CHECK(scheduler.enqueue(busy_group, request));
        }

        const std::vector<Dispatch> dispatches =
            scheduler.runUntil(2'000'000'000LL);
        std::size_t busy_count = 0U;
        for (const Dispatch& dispatch : dispatches) {
            if (dispatch.node == busy_group) {
                ++busy_count;
            }
        }
        CHECK(busy_count >= 29U);
        CHECK(dispatches.size() == busy_count);
        CHECK(!scheduler.isActive(idle_group));
    }

    {
        HierarchicalIoScheduler scheduler;
        const NodeId group_a = scheduler.addChild(scheduler.root(), 1U);
        const NodeId group_b = scheduler.addChild(scheduler.root(), 1U);

        IoLimits device;
        device.rbps = 1000U;
        scheduler.setDeviceLimits(device);

        IoRequest request;
        request.op = IoOp::Read;
        request.bytes = 100U;
        request.iops = 1U;
        for (std::size_t i = 0; i < 3U; ++i) {
            CHECK(scheduler.enqueue(group_a, request));
        }
        for (std::size_t i = 0; i < 2U; ++i) {
            CHECK(scheduler.enqueue(group_b, request));
        }

        const std::vector<Dispatch> dispatches = scheduler.runUntil(0);
        CHECK(dispatches.size() == 5U);
        for (const Dispatch& dispatch : dispatches) {
            CHECK(dispatch.admitted_at == 0);
        }
    }
}

void testWeightedDeviceCapacityPolling() {
    HierarchicalIoScheduler scheduler;
    const NodeId group_a = scheduler.addChild(scheduler.root(), 1U);
    const NodeId group_b = scheduler.addChild(scheduler.root(), 3U);

    IoLimits device;
    device.rbps = 1000U;
    scheduler.setDeviceLimits(device);

    IoRequest request;
    request.op = IoOp::Read;
    request.bytes = 100U;
    request.iops = 1U;
    for (std::size_t i = 0; i < 5000U; ++i) {
        CHECK(scheduler.enqueue(group_a, request));
        CHECK(scheduler.enqueue(group_b, request));
    }

    std::size_t a_count = 0U;
    std::size_t b_count = 0U;
    for (Nanoseconds now = 0; now <= 10'000'000'000LL;
         now += 1'000'000LL) {
        const auto dispatch = scheduler.tryDispatch(now);
        if (!dispatch.has_value()) {
            continue;
        }
        if (dispatch->node == group_a) {
            ++a_count;
        } else if (dispatch->node == group_b) {
            ++b_count;
        }
    }
    CHECK(a_count >= 24U && a_count <= 31U);
    CHECK(b_count >= 79U && b_count <= 86U);
}

void testCapRemovalDoesNotBurst() {
    HierarchicalIoScheduler scheduler;
    const NodeId group_a = scheduler.addChild(scheduler.root(), 1U);
    const NodeId group_b = scheduler.addChild(scheduler.root(), 1U);
    const NodeId leaf_a = scheduler.addChild(group_a, 1U);
    const NodeId leaf_b = scheduler.addChild(group_b, 1U);

    IoLimits cap_a;
    cap_a.rbps = 100U;
    CHECK(scheduler.setLimits(group_a, cap_a));

    IoLimits device;
    device.rbps = 1000U;
    scheduler.setDeviceLimits(device);

    IoRequest request;
    request.op = IoOp::Read;
    request.bytes = 100U;
    request.iops = 1U;
    for (std::size_t i = 0; i < 5000U; ++i) {
        CHECK(scheduler.enqueue(leaf_a, request));
        CHECK(scheduler.enqueue(leaf_b, request));
    }

    const std::vector<Dispatch> capped =
        scheduler.runUntil(10'000'000'000LL);
    std::size_t capped_a = 0U;
    std::size_t capped_b = 0U;
    for (const Dispatch& dispatch : capped) {
        if (dispatch.node == leaf_a) {
            ++capped_a;
        } else if (dispatch.node == leaf_b) {
            ++capped_b;
        }
    }
    CHECK(capped_a >= 9U && capped_a <= 12U);
    CHECK(capped_b >= 96U && capped_b <= 101U);

    CHECK(scheduler.setLimits(group_a, IoLimits{}));
    const std::vector<Dispatch> uncapped =
        scheduler.runUntil(20'000'000'000LL);
    std::size_t uncapped_a = 0U;
    std::size_t uncapped_b = 0U;
    for (const Dispatch& dispatch : uncapped) {
        if (dispatch.node == leaf_a) {
            ++uncapped_a;
        } else if (dispatch.node == leaf_b) {
            ++uncapped_b;
        }
    }
    CHECK(uncapped_a >= 45U && uncapped_a <= 60U);
    CHECK(uncapped_b >= 45U && uncapped_b <= 60U);
}

void testAntiStarvationAfterIdle() {
    HierarchicalIoScheduler scheduler;
    const NodeId group_a = scheduler.addChild(scheduler.root(), 1U);
    const NodeId group_b = scheduler.addChild(scheduler.root(), 1U);
    const NodeId a = scheduler.addChild(group_a, 1U);
    const NodeId b = scheduler.addChild(group_b, 1U);
    CHECK(scheduler.maxLagCredit() == 0.0);

    IoRequest request;
    request.op = IoOp::Read;
    request.bytes = 1U;
    request.iops = 1U;
    for (std::size_t i = 0; i < 6000U; ++i) {
        CHECK(scheduler.enqueue(b, request));
    }
    for (std::size_t i = 0; i < 1000U; ++i) {
        CHECK(scheduler.tryDispatch(0).has_value());
    }

    for (std::size_t i = 0; i < 6000U; ++i) {
        CHECK(scheduler.enqueue(a, request));
    }
    std::size_t a_count = 0U;
    std::size_t b_count = 0U;
    for (std::size_t i = 0; i < 2000U; ++i) {
        const auto dispatch = scheduler.tryDispatch(0);
        CHECK(dispatch.has_value());
        if (!dispatch.has_value()) {
            break;
        }
        if (dispatch->node == a) {
            ++a_count;
        } else if (dispatch->node == b) {
            ++b_count;
        }
    }
    CHECK_NEAR(static_cast<double>(a_count), 1000.0, 40.0);
    CHECK_NEAR(static_cast<double>(b_count), 1000.0, 40.0);
}

void testDynamicTreeUpdates() {
    HierarchicalIoScheduler scheduler;
    const NodeId group_a = scheduler.addChild(scheduler.root(), 1U);
    const NodeId group_b = scheduler.addChild(scheduler.root(), 1U);
    const NodeId a = scheduler.addChild(group_a, 1U);
    const NodeId b = scheduler.addChild(group_b, 1U);

    std::map<NodeId, IoRates> demand;
    setDemand(demand, a);
    setDemand(demand, b);
    IoRates capacity;
    capacity.rbps = 1000.0;
    AllocationResult plan = scheduler.computeAllocation(capacity, demand);
    CHECK_NEAR(plan.share(a, IoResource::ReadBps), 500.0, 1.0e-6);

    CHECK(scheduler.setWeight(group_b, 3U));
    CHECK(scheduler.weightOf(group_b) == 3U);
    plan = scheduler.computeAllocation(capacity, demand);
    CHECK_NEAR(plan.share(a, IoResource::ReadBps), 250.0, 1.0e-6);
    CHECK_NEAR(plan.share(b, IoResource::ReadBps), 750.0, 1.0e-6);

    CHECK(scheduler.setLimit(a, IoResource::ReadBps,
                             std::optional<std::uint64_t>(100U)));
    const std::optional<IoLimits> a_limits = scheduler.limitsOf(a);
    CHECK(a_limits.has_value());
    if (a_limits.has_value()) {
        CHECK(a_limits->rbps.has_value());
        if (a_limits->rbps.has_value()) {
            CHECK(*a_limits->rbps == 100U);
        }
    }
    plan = scheduler.computeAllocation(capacity, demand);
    CHECK_NEAR(plan.share(a, IoResource::ReadBps), 100.0, 1.0e-6);
    CHECK_NEAR(plan.share(b, IoResource::ReadBps), 900.0, 1.0e-6);
    CHECK(scheduler.setLimit(a, IoResource::ReadBps, std::nullopt));

    IoRequest request;
    request.bytes = 32U;
    request.iops = 1U;
    CHECK(scheduler.enqueue(a, request));
    CHECK(scheduler.enqueue(a, request));
    CHECK(scheduler.enqueue(b, request));
    CHECK(scheduler.pendingAt(group_a) == 2U);
    CHECK(scheduler.pendingAt(group_b) == 1U);
    CHECK(scheduler.pending() == 3U);

    CHECK(!scheduler.removeNode(group_a));
    CHECK(scheduler.removeSubtree(a));
    CHECK(!scheduler.contains(a));
    CHECK(scheduler.pendingAt(group_a) == 0U);
    CHECK(scheduler.pending() == 1U);
    CHECK(!scheduler.isActive(group_a));
    CHECK(scheduler.isActive(group_b));

    const auto dispatch = scheduler.dispatchNext();
    CHECK(dispatch.has_value());
    if (dispatch.has_value()) {
        CHECK(dispatch->node == b);
    }
    CHECK(scheduler.pending() == 0U);
    CHECK(!scheduler.isActive(scheduler.root()));

    CHECK(scheduler.removeSubtree(group_b));
    CHECK(scheduler.nodeCount() == 2U);
    CHECK(!scheduler.removeSubtree(scheduler.root()));
}

void testSchedulingMetric() {
    HierarchicalIoScheduler scheduler;
    scheduler.setCostMetric(CostMetric::Iops);
    CHECK(scheduler.costMetric() == CostMetric::Iops);
    scheduler.setMaxLagCredit(64.0);
    CHECK(scheduler.maxLagCredit() == 64.0);
    scheduler.setBurstWindow(2'000'000'000LL);
    CHECK(scheduler.burstWindow() == 2'000'000'000LL);
}

}

int main() {
    testThreeLevelWeightConvergence();
    testDonationAndCaps();
    testAncestorLimitsAndFourDimensions();
    testIdleSubtreeYields();
    testSchedulerDonationWithDeviceCapacity();
    testWeightedDeviceCapacityPolling();
    testCapRemovalDoesNotBurst();
    testAntiStarvationAfterIdle();
    testDynamicTreeUpdates();
    testSchedulingMetric();

    if (failures != 0) {
        std::cerr << failures << " test checks failed\n";
        return 1;
    }
    std::cout << "all tests passed\n";
    return 0;
}
