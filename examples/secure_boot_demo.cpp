#include <cstdio>

#include "iopmp/iopmp_policy.hpp"

using namespace iopmp;

int main() {
    // One memory domain, two entries, two bus initiators (RRIDs).
    auto controller = Iopmp::create(
        IopmpConfig{AddressGeometry::create(32, 0).value(), 1, 2, 2});
    if (!controller) {
        std::printf("failed to build IOPMP: %s\n",
                    toString(controller.status()));
        return 1;
    }

    IopmpPolicy policy;
    policy.geometry = controller.value().geometry();

    DomainPolicy domain;
    domain.rules.push_back(
        EntryRule{AddressMode::Tor, 0x0000, 0x2000, 0, true, false});
    domain.rules.push_back(
        EntryRule{AddressMode::Napot, 0x8000, 0, 64, true, true});
    policy.domains.push_back(std::move(domain));
    policy.sources.push_back(SourceMapping{0, 0});  // UART controller
    policy.sources.push_back(SourceMapping{1, 0});  // DMA engine

    SecureBootService boot(controller.value());
    VerifyReport report = boot.bootstrap(policy);
    std::printf("secure-boot verification: %s\n",
                report.summarize().c_str());
    if (!report.passed) {
        return 2;
    }

    struct Probe {
        Rrid rrid;
        Pa address;
        AccessType access;
        const char* label;
    };
    const Probe probes[] = {
        {0, 0x1000, AccessType::Read, "UART read"},
        {0, 0x1000, AccessType::Write, "UART write"},
        {1, 0x8010, AccessType::Write, "DMA SRAM write"},
        {1, 0x5000, AccessType::Read, "DMA stray read"},
    };

    for (const Probe& probe : probes) {
        auto admission =
            boot.admitSource(probe.rrid, probe.address, probe.access);
        std::printf("%-16s -> %s (%s)\n", probe.label,
                    admission.admitted ? "ADMITTED" : "REJECTED",
                    toString(admission.reason));
    }
    return 0;
}
