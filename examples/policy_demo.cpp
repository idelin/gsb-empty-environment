#include <iostream>

#include "capaudit/reachability.hpp"
#include "capaudit/vfs_caps.hpp"

using namespace capaudit;

int main() {
    // An unprivileged container entrypoint: no caps, full bounding set.
    ProcCreds start = ProcCreds::unprivileged(1000u, 1000u);

    // Image inventory collected from the container rootfs.
    FileCreds launcher = FileCreds::setUidRoot("/usr/bin/launcher");

    FileCreds relay = FileCreds::plain("/usr/bin/relay");
    relay.setFileCaps(
        makeFileCapV2(NO_CAPS, CapSet{CAP_SYS_PTRACE}, true));

    FileCreds admin = FileCreds::plain("/usr/bin/admin");
    admin.setFileCaps(makeFileCapV2(
        CapSet{CAP_SYS_ADMIN}, CapSet{CAP_SYS_ADMIN}, true));

    std::vector<FileCreds> images{launcher, relay, admin};

    SearchConfig config;
    config.targetCaps = defaultHighRiskCaps();
    config.maxDepth = 6u;

    SearchReport report = runReachability(start, images, config);
    std::cout << renderReport(report);

    // Demonstration of strict xattr rejection.
    std::vector<std::uint8_t> truncated(17u, 0u);
    ParseResult malformed = parseVfsCap(truncated);
    std::cout << "truncated xattr -> " << parseErrorName(malformed.error)
              << "\n";

    return report.vulnerable() ? 1 : 0;
}
