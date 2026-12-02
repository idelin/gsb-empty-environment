#include <cstdio>
#include <string>
#include <vector>

#include "lldp/adjacency_table.hpp"

int main() {
    using namespace lldp;

    VirtualClock clock;
    AdjacencyTable table(clock, 8, OverflowPolicy::kEvictOldest);

    LldpFrame frame;
    frame.chassis_id.subtype =
        static_cast<std::uint8_t>(ChassisIdSubtype::kMacAddress);
    frame.chassis_id.value = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
    frame.port_id.subtype =
        static_cast<std::uint8_t>(PortIdSubtype::kLocallyAssigned);
    frame.port_id.value = {'E', 't', 'h', '0'};
    frame.ttl_seconds = 120;
    frame.has_system_name = true;
    frame.system_name = "rack-leaf-01";

    std::vector<std::uint8_t> wire;
    if (!EncodeFrame(frame, wire)) {
        return 1;
    }

    table.receive("swp1", wire);
    std::printf("swp1 neighbors: %zu\n", table.neighbor_count("swp1"));

    clock.advance(60000);
    table.age_expired();
    std::printf("after 60s: %zu\n", table.neighbor_count("swp1"));

    frame.ttl_seconds = 0;
    EncodeFrame(frame, wire);
    table.receive("swp1", wire);
    std::printf("after shutdown: %zu\n", table.neighbor_count("swp1"));

    for (const NeighborEvent& event : table.take_events()) {
        std::printf("event: %s on %s\n",
                    NeighborChangeName(event.type),
                    event.local_port.c_str());
    }
    return 0;
}
