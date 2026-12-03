#include <vector>

#include "tdisp/tdisp_monitor.hpp"
#include "test_macros.hpp"

using namespace tdisp;

namespace {

constexpr uint64_t kWindowBase = 0x80000000ULL;

TdispMonitor makeMonitor() {
    return TdispMonitor(
        std::vector<AddressWindow>{{kWindowBase, 0x40000000ULL}});
}

TdiId makeTdi(uint8_t index) {
    TdiId id;
    id.bus = 0x0B;
    id.device = 1;
    id.interfaceIndex = index;
    return id;
}

ConfigDigest makeDigest(uint8_t marker) {
    ConfigDigest digest{};
    digest[0] = marker;
    digest[15] = static_cast<uint8_t>(marker + 1);
    return digest;
}

InterfaceReport makeReport(const TdiId& id, uint64_t sequence,
                           const ConfigDigest& digest,
                           std::vector<MmioRange> ranges) {
    InterfaceReport report;
    report.tdi = id;
    report.reportSequence = sequence;
    report.configDigest = digest;
    report.mmioRanges = std::move(ranges);
    return report;
}

LockRequest makeLock(const TdiId& id, TenantId tenant,
                     const ConfigDigest& digest,
                     std::vector<MmioRange> ranges) {
    LockRequest request;
    request.tdi = id;
    request.requester = tenant;
    request.expectedConfigDigest = digest;
    request.baselineMmio = std::move(ranges);
    return request;
}

void testRegistration() {
    TdispMonitor monitor = makeMonitor();
    const TdiId id = makeTdi(0);
    CHECK_OK(monitor.registerInterface(id));
    CHECK_STATUS(monitor.registerInterface(id),
                 TdispStatus::InterfaceAlreadyRegistered);
    CHECK_TRUE(monitor.interfaceCount() == 1);
    CHECK_TRUE(monitor.getState(id) == TdiState::Insecure);

    CHECK_STATUS(monitor.interceptReport(makeReport(
                     makeTdi(9), 1, makeDigest(1),
                     std::vector<MmioRange>{{kWindowBase, 0x1000}})),
                 TdispStatus::UnknownInterface);

    CHECK_OK(monitor.deregisterInterface(id));
    CHECK_STATUS(monitor.deregisterInterface(id),
                 TdispStatus::UnknownInterface);
}

void testHappyPathLifecycle() {
    TdispMonitor monitor = makeMonitor();
    const TdiId id = makeTdi(0);
    const TenantId tenant{100};
    const ConfigDigest digest = makeDigest(0x01);
    const std::vector<MmioRange> mapping{{kWindowBase, 0x1000}};

    CHECK_OK(monitor.registerInterface(id));
    CHECK_OK(monitor.interceptReport(makeReport(id, 1, digest, mapping)));
    CHECK_OK(monitor.lockInterface(makeLock(id, tenant, digest, mapping)));
    CHECK_TRUE(monitor.getState(id) == TdiState::Locked);

    CHECK_STATUS(monitor.authorizePassthrough(id, tenant),
                 TdispStatus::InvalidStateTransition);

    StateChangeRequest run;
    run.tdi = id;
    run.requester = tenant;
    run.targetState = TdiState::Running;
    run.verifyConfigDigest = true;
    run.observedConfigDigest = digest;
    CHECK_OK(monitor.requestStateChange(run));
    CHECK_TRUE(monitor.getState(id) == TdiState::Running);

    CHECK_OK(monitor.authorizePassthrough(id, tenant));

    StateChangeRequest backToLocked = run;
    backToLocked.targetState = TdiState::Locked;
    CHECK_OK(monitor.requestStateChange(backToLocked));

    StateChangeRequest unlock = run;
    unlock.targetState = TdiState::Insecure;
    CHECK_OK(monitor.requestStateChange(unlock));

    TdiContext context;
    CHECK_TRUE(monitor.getContext(id, context));
    CHECK_TRUE(context.state == TdiState::Insecure);
    CHECK_FALSE(context.owner.valid());
    CHECK_TRUE(context.mmioBaseline.empty());
    CHECK_OK(monitor.deregisterInterface(id));
}

void testFrozenConfigAndMapping() {
    TdispMonitor monitor = makeMonitor();
    const TdiId id = makeTdi(1);
    const TenantId tenant{101};
    const ConfigDigest digest = makeDigest(0x02);
    const std::vector<MmioRange> mapping{{kWindowBase, 0x2000}};

    CHECK_OK(monitor.registerInterface(id));
    CHECK_OK(monitor.interceptReport(makeReport(id, 1, digest, mapping)));
    CHECK_OK(monitor.lockInterface(makeLock(id, tenant, digest, mapping)));

    InterfaceReport tampered =
        makeReport(id, 2, makeDigest(0x09), mapping);
    CHECK_STATUS(monitor.interceptReport(tampered),
                 TdispStatus::ConfigDigestMismatch);
    CHECK_TRUE(monitor.getState(id) == TdiState::Error);

    TdiContext context;
    CHECK_TRUE(monitor.getContext(id, context));
    CHECK_TRUE(context.errorCount == 1);

    CHECK_STATUS(monitor.authorizePassthrough(id, tenant),
                 TdispStatus::InvalidStateTransition);
    CHECK_STATUS(monitor.recover(makeTdi(7)),
                 TdispStatus::UnknownInterface);
    CHECK_OK(monitor.recover(id));
    CHECK_TRUE(monitor.getState(id) == TdiState::Insecure);
}

void testTenantOwnership() {
    TdispMonitor monitor = makeMonitor();
    const TdiId id = makeTdi(2);
    const TenantId owner{200};
    const TenantId attacker{201};
    const ConfigDigest digest = makeDigest(0x03);
    const std::vector<MmioRange> mapping{{kWindowBase, 0x1000}};

    CHECK_OK(monitor.registerInterface(id));
    CHECK_OK(monitor.lockInterface(makeLock(id, owner, digest, mapping)));

    StateChangeRequest attack;
    attack.tdi = id;
    attack.requester = attacker;
    attack.targetState = TdiState::Running;
    CHECK_STATUS(monitor.requestStateChange(attack),
                 TdispStatus::WrongTenant);
    CHECK_TRUE(monitor.getState(id) == TdiState::Error);

    CHECK_OK(monitor.recover(id));
    CHECK_OK(monitor.deregisterInterface(id));
    CHECK_TRUE(monitor.interfaceCount() == 0);
}

void testCrossTenantMmioConflict() {
    TdispMonitor monitor = makeMonitor();
    const TdiId first = makeTdi(0);
    const TdiId second = makeTdi(1);
    const TenantId tenantA{300};
    const TenantId tenantB{301};
    const std::vector<MmioRange> mappingA{{kWindowBase, 0x4000}};
    const std::vector<MmioRange> mappingB{{kWindowBase + 0x2000, 0x2000}};

    CHECK_OK(monitor.registerInterface(first));
    CHECK_OK(monitor.registerInterface(second));
    CHECK_OK(monitor.lockInterface(
        makeLock(first, tenantA, makeDigest(0x04), mappingA)));

    CHECK_STATUS(monitor.lockInterface(
                     makeLock(second, tenantB, makeDigest(0x05), mappingB)),
                 TdispStatus::CrossTenantMmioConflict);
    CHECK_TRUE(monitor.getState(second) == TdiState::Error);
    CHECK_TRUE(monitor.getState(first) == TdiState::Locked);

    CHECK_OK(monitor.recover(second));
    const std::vector<MmioRange> disjointMapping{
        {kWindowBase + 0x10000, 0x1000}};
    CHECK_OK(monitor.lockInterface(
        makeLock(second, tenantB, makeDigest(0x05), disjointMapping)));
}

void testPassthroughGate() {
    TdispMonitor monitor = makeMonitor();
    const TdiId id = makeTdi(3);
    const TenantId tenant{400};
    const ConfigDigest digest = makeDigest(0x06);
    const std::vector<MmioRange> mapping{{kWindowBase, 0x1000}};

    CHECK_OK(monitor.registerInterface(id));
    CHECK_STATUS(monitor.authorizePassthrough(id, tenant),
                 TdispStatus::InvalidStateTransition);

    CHECK_OK(monitor.lockInterface(makeLock(id, tenant, digest, mapping)));
    CHECK_STATUS(monitor.authorizePassthrough(id, tenant),
                 TdispStatus::InvalidStateTransition);

    StateChangeRequest run;
    run.tdi = id;
    run.requester = tenant;
    run.targetState = TdiState::Running;
    CHECK_OK(monitor.requestStateChange(run));
    CHECK_STATUS(monitor.authorizePassthrough(id, TenantId{401}),
                 TdispStatus::WrongTenant);
    CHECK_STATUS(monitor.authorizePassthrough(id, TenantId::none()),
                 TdispStatus::WrongTenant);
    CHECK_OK(monitor.authorizePassthrough(id, tenant));
}

}  // namespace

int main() {
    testRegistration();
    testHappyPathLifecycle();
    testFrozenConfigAndMapping();
    testTenantOwnership();
    testCrossTenantMmioConflict();
    testPassthroughGate();
    return tdisp_test::finish("monitor");
}
