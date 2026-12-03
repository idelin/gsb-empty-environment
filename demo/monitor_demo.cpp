#include <cstdio>
#include <vector>

#include "tdisp/sha256.hpp"
#include "tdisp/tdisp_monitor.hpp"

using namespace tdisp;

namespace {

constexpr uint64_t kWindowBase = 0x80000000ULL;

TdiId tdi(uint8_t index) {
    TdiId id;
    id.segment = 0;
    id.bus = 0x03;
    id.device = 0;
    id.function = 0;
    id.interfaceIndex = index;
    return id;
}

ConfigDigest digestOf(const std::string& label) {
    return Sha256::hash(Span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(label.data()), label.size()));
}

void printResult(const char* scenario, const ValidationResult& result) {
    if (result) {
        std::printf("[%s] ALLOWED\n", scenario);
    } else {
        std::printf("[%s] BLOCKED (%s): %s\n", scenario,
                    toString(result.status), result.detail.c_str());
    }
}

void runCompliantBinding(TdispMonitor& monitor) {
    const TdiId id = tdi(0);
    const TenantId tenant{5001};
    const ConfigDigest baseline = digestOf("GPU-T0-config-v1");
    const std::vector<MmioRange> mapping{{kWindowBase, 0x10000}};

    monitor.registerInterface(id);

    InterfaceReport report;
    report.tdi = id;
    report.reportSequence = 1;
    report.configDigest = baseline;
    report.mmioRanges = mapping;
    printResult("compliant report", monitor.interceptReport(report));

    LockRequest lock;
    lock.tdi = id;
    lock.requester = tenant;
    lock.expectedConfigDigest = baseline;
    lock.baselineMmio = mapping;
    printResult("lock interface", monitor.lockInterface(lock));

    StateChangeRequest run;
    run.tdi = id;
    run.requester = tenant;
    run.targetState = TdiState::Running;
    run.verifyConfigDigest = true;
    run.observedConfigDigest = baseline;
    printResult("start services", monitor.requestStateChange(run));

    printResult("pre-bind authorization",
                monitor.authorizePassthrough(id, tenant));
}

void runTamperedConfig(TdispMonitor& monitor) {
    const TdiId id = tdi(1);
    const TenantId tenant{5002};
    const ConfigDigest baseline = digestOf("NVMe-T1-config-v1");
    const std::vector<MmioRange> mapping{{kWindowBase + 0x20000, 0x2000}};

    monitor.registerInterface(id);
    monitor.lockInterface(
        LockRequest{id, tenant, baseline, mapping});

    InterfaceReport tampered;
    tampered.tdi = id;
    tampered.reportSequence = 1;
    tampered.configDigest = digestOf("NVMe-T1-config-TAMPERED");
    tampered.mmioRanges = mapping;
    printResult("post-lock config mutation",
                monitor.interceptReport(tampered));

    printResult("passthrough after violation",
                monitor.authorizePassthrough(id, tenant));
}

void runOutOfBoundsMmio(TdispMonitor& monitor) {
    const TdiId id = tdi(2);
    const TenantId tenant{5003};
    const ConfigDigest baseline = digestOf("NIC-T2-config-v1");
    const std::vector<MmioRange> illegalMapping{{0x0ULL, 0x4000}};

    monitor.registerInterface(id);

    InterfaceReport report;
    report.tdi = id;
    report.reportSequence = 1;
    report.configDigest = baseline;
    report.mmioRanges = illegalMapping;
    printResult("out-of-bounds MMIO claim",
                monitor.interceptReport(report));

    LockRequest lock;
    lock.tdi = id;
    lock.requester = tenant;
    lock.expectedConfigDigest = baseline;
    lock.baselineMmio = illegalMapping;
    printResult("lock with illegal mapping", monitor.lockInterface(lock));
}

void runCrossTenantConflict(TdispMonitor& monitor) {
    const TdiId first = tdi(3);
    const TdiId second = tdi(4);
    const TenantId tenantA{5004};
    const TenantId tenantB{5005};

    monitor.registerInterface(first);
    monitor.registerInterface(second);

    monitor.lockInterface(LockRequest{
        first, tenantA, digestOf("A-config"),
        std::vector<MmioRange>{{kWindowBase + 0x40000, 0x8000}}});

    LockRequest conflict;
    conflict.tdi = second;
    conflict.requester = tenantB;
    conflict.expectedConfigDigest = digestOf("B-config");
    conflict.baselineMmio = {
        MmioRange{kWindowBase + 0x44000, 0x4000}};  // overlaps tenant A
    printResult("cross-tenant MMIO conflict",
                monitor.lockInterface(conflict));
}

}  // namespace

int main() {
    TdispMonitor monitor(
        std::vector<AddressWindow>{{kWindowBase, 0x40000000ULL}});

    std::puts("== TDISP security monitor interception demo ==\n");
    runCompliantBinding(monitor);
    std::puts("");
    runTamperedConfig(monitor);
    std::puts("");
    runOutOfBoundsMmio(monitor);
    std::puts("");
    runCrossTenantConflict(monitor);
    return 0;
}
