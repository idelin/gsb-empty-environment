// SPDX-License-Identifier: MIT
//
// Minimal usage demonstration for the embeddable ZNS controller.

#include <cstdio>
#include <cstdlib>

#include "zns/zns.hpp"

int main() {
    zns::ControllerConfig limits;
    limits.max_active_resources = 4;       // MAR
    limits.max_open_resources = 2;         // MOR
    limits.max_zone_append_size_lbas = 8;  // ZASL

    zns::ZnsController controller(limits);

    // Four zones of 16 LBAs each; only 12 LBAs (ZCAP) are writable.
    for (std::uint64_t i = 0; i < 4; ++i) {
        zns::ZoneConfig zone;
        zone.start_lba = i * 16;
        zone.zone_size = 16;
        zone.capacity = 12;
        if (controller.addZone(zone) != zns::ZnsStatus::kSuccess) {
            return EXIT_FAILURE;
        }
    }

    std::uint64_t allocated_lba = 0;
    zns::ZnsStatus status =
        controller.zoneAppend(0, 8, allocated_lba);
    std::printf("append status=%s lba=%llu wp=",
                zns::ZnsController::statusString(status),
                static_cast<unsigned long long>(allocated_lba));

    zns::ZoneInfo info;
    controller.getZoneInfo(0, info);
    std::printf("%llu state=%s\n",
                static_cast<unsigned long long>(info.write_pointer),
                zns::ZnsController::stateString(info.state));

    status = controller.enableZrwa(16, 4);
    std::printf("zrwa status=%s\n",
                zns::ZnsController::statusString(status));
    status = controller.writeZrwa(18, 2);
    std::printf("zrwa write status=%s\n",
                zns::ZnsController::statusString(status));
    status = controller.flushZrwa(16);
    controller.getZoneInfo(16, info);
    std::printf("flush status=%s wp=%llu\n",
                zns::ZnsController::statusString(status),
                static_cast<unsigned long long>(info.write_pointer));

    return EXIT_SUCCESS;
}
