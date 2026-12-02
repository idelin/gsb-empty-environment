#include "test_framework.hpp"
#include "test_helpers.hpp"

#include "lldp/adjacency_table.hpp"

using namespace lldp;
using namespace lldp_test;

namespace {

NeighborKey MakeNeighborKey(std::uint8_t chassis_last,
                            std::uint8_t port_last) {
    NeighborKey key;
    key.chassis_id.subtype = 4;
    key.chassis_id.value = {0, 1, 2, 3, 4, chassis_last};
    key.port_id.subtype = 7;
    key.port_id.value = {'p', port_last};
    return key;
}

LldpFrame MakeNeighborFrame(std::uint8_t chassis_last,
                            std::uint8_t port_last,
                            std::uint16_t ttl = 10) {
    LldpFrame frame;
    frame.chassis_id.subtype = 4;
    frame.chassis_id.value = {0, 1, 2, 3, 4, chassis_last};
    frame.port_id.subtype = 7;
    frame.port_id.value = {'p', port_last};
    frame.ttl_seconds = ttl;
    return frame;
}

Bytes EncodeNeighbor(std::uint8_t chassis_last,
                     std::uint8_t port_last,
                     std::uint16_t ttl = 10) {
    Bytes wire;
    EncodeFrame(MakeNeighborFrame(chassis_last, port_last, ttl), wire);
    return wire;
}

} // namespace

TEST_CASE(MultipleNeighborsSharePortWithoutCollision) {
    VirtualClock clock;
    AdjacencyTable table(clock);

    table.receive("Ethernet1", EncodeNeighbor(0x10, 1));
    table.receive("Ethernet1", EncodeNeighbor(0x20, 2));
    table.receive("Ethernet2", EncodeNeighbor(0x10, 1));

    CHECK_EQ(table.neighbor_count("Ethernet1"), 2u);
    CHECK_EQ(table.neighbor_count("Ethernet2"), 1u);

    Neighbor neighbor;
    CHECK(table.lookup("Ethernet1", MakeNeighborKey(0x10, 1), neighbor));
    CHECK(table.lookup("Ethernet1", MakeNeighborKey(0x20, 2), neighbor));
    CHECK(!table.lookup("Ethernet1", MakeNeighborKey(0x30, 3), neighbor));

    PortStats stats = table.stats("Ethernet1");
    CHECK_EQ(stats.frames_received, 2u);
    CHECK_EQ(stats.frames_accepted, 2u);
    CHECK_EQ(stats.neighbors_added, 2u);
    CHECK_EQ(stats.frames_rejected_malformed, 0u);
}

TEST_CASE(TtlZeroImmediatelyEvictsAndNotifies) {
    VirtualClock clock;
    AdjacencyTable table(clock);

    table.receive("Ethernet1", EncodeNeighbor(0x10, 1, 30));
    CHECK_EQ(table.neighbor_count("Ethernet1"), 1u);

    clock.advance(1000);
    ReceiveResult shutdown =
        table.receive("Ethernet1", EncodeNeighbor(0x10, 1, 0));
    CHECK(shutdown.accepted);
    CHECK(shutdown.shutdown);
    CHECK_EQ(table.neighbor_count("Ethernet1"), 0u);

    Neighbor neighbor;
    CHECK(!table.lookup("Ethernet1", MakeNeighborKey(0x10, 1), neighbor));

    std::vector<NeighborEvent> events = table.take_events();
    CHECK_EQ(events.size(), 2u);
    CHECK_EQ(events[0].type, NeighborChangeType::kAdded);
    CHECK_EQ(events[1].type, NeighborChangeType::kRemovedShutdown);
    CHECK(events[1].key == MakeNeighborKey(0x10, 1));
    CHECK_EQ(events[1].at, 1000u);

    PortStats stats = table.stats("Ethernet1");
    CHECK_EQ(stats.shutdown_frames, 1u);
    CHECK_EQ(stats.current_neighbors, 0u);

    // A second shutdown for the same key stays quiet but is counted.
    table.receive("Ethernet1", EncodeNeighbor(0x10, 1, 0));
    CHECK_EQ(table.stats("Ethernet1").shutdown_frames, 2u);
    CHECK_EQ(table.events().size(), 0u);
}

TEST_CASE(VirtualClockDrivesAgingToTheInstant) {
    VirtualClock clock;
    AdjacencyTable table(clock);

    table.receive_frame("Ethernet1", MakeNeighborFrame(0x10, 1, 10));
    clock.advance(5000);
    table.receive_frame("Ethernet1", MakeNeighborFrame(0x20, 2, 10));

    clock.advance(4999);
    CHECK_EQ(table.age_expired(), 0u);
    CHECK_EQ(table.neighbor_count("Ethernet1"), 2u);

    clock.advance(1);
    CHECK_EQ(table.age_expired(), 1u);
    CHECK_EQ(table.neighbor_count("Ethernet1"), 1u);

    Neighbor remaining;
    CHECK(table.lookup("Ethernet1", MakeNeighborKey(0x20, 2), remaining));

    clock.advance(5000); // now = 15000: second entry reaches its deadline.
    CHECK_EQ(table.age_expired(), 1u);
    CHECK_EQ(table.neighbor_count("Ethernet1"), 0u);

    std::vector<NeighborEvent> events = table.take_events();
    CHECK_EQ(events.size(), 4u);
    CHECK_EQ(events[2].type, NeighborChangeType::kRemovedAged);
    CHECK(events[2].key == MakeNeighborKey(0x10, 1));
    CHECK_EQ(events[3].type, NeighborChangeType::kRemovedAged);
    CHECK(events[3].key == MakeNeighborKey(0x20, 2));
    CHECK_EQ(table.stats("Ethernet1").neighbors_aged, 2u);
}

TEST_CASE(RejectNewOverflowRecordsTooManyNeighbors) {
    VirtualClock clock;
    AdjacencyTable table(clock, 2, OverflowPolicy::kRejectNew);

    table.receive_frame("Ethernet1", MakeNeighborFrame(0x10, 1));
    table.receive_frame("Ethernet1", MakeNeighborFrame(0x20, 2));
    ReceiveResult rejected =
        table.receive_frame("Ethernet1", MakeNeighborFrame(0x30, 3));

    CHECK(!rejected.accepted);
    CHECK(rejected.overflow);
    CHECK_EQ(table.neighbor_count("Ethernet1"), 2u);

    PortStats stats = table.stats("Ethernet1");
    CHECK_EQ(stats.too_many_neighbors, 1u);

    std::vector<NeighborEvent> events = table.take_events();
    CHECK_EQ(events.size(), 3u);
    CHECK_EQ(events[2].type, NeighborChangeType::kRejectedOverflow);

    // Refreshing an existing key at capacity must never count as overflow.
    ReceiveResult refresh =
        table.receive_frame("Ethernet1", MakeNeighborFrame(0x10, 1));
    CHECK(refresh.accepted);
    CHECK(!refresh.overflow);
    CHECK_EQ(table.stats("Ethernet1").too_many_neighbors, 1u);
}

TEST_CASE(EvictOldestOverflowKeepsTopologyBounded) {
    VirtualClock clock;
    AdjacencyTable table(clock, 2, OverflowPolicy::kEvictOldest);

    table.receive_frame("Ethernet1", MakeNeighborFrame(0x10, 1));
    clock.advance(1000);
    table.receive_frame("Ethernet1", MakeNeighborFrame(0x20, 2));
    clock.advance(1000);
    ReceiveResult accepted =
        table.receive_frame("Ethernet1", MakeNeighborFrame(0x30, 3));

    CHECK(accepted.accepted);
    CHECK(accepted.overflow);
    CHECK_EQ(table.neighbor_count("Ethernet1"), 2u);

    Neighbor neighbor;
    CHECK(!table.lookup("Ethernet1", MakeNeighborKey(0x10, 1), neighbor));
    CHECK(table.lookup("Ethernet1", MakeNeighborKey(0x20, 2), neighbor));
    CHECK(table.lookup("Ethernet1", MakeNeighborKey(0x30, 3), neighbor));

    std::vector<NeighborEvent> events = table.take_events();
    CHECK_EQ(events.size(), 4u);
    CHECK_EQ(events[2].type, NeighborChangeType::kRemovedEvicted);
    CHECK(events[2].key == MakeNeighborKey(0x10, 1));
    CHECK_EQ(events[3].type, NeighborChangeType::kAdded);
    CHECK_EQ(table.stats("Ethernet1").neighbors_evicted, 1u);
    CHECK_EQ(table.stats("Ethernet1").too_many_neighbors, 1u);
}

TEST_CASE(AttributeChangesEmitFieldLevelDiffs) {
    VirtualClock clock;
    AdjacencyTable table(clock);

    LldpFrame first = MakeNeighborFrame(0x10, 1, 10);
    first.has_system_name = true;
    first.system_name = "leaf-A";
    first.has_system_capabilities = true;
    first.system_capabilities = SystemCapabilities{0x0004, 0x0004};
    table.receive_frame("Ethernet1", first);

    LldpFrame second = MakeNeighborFrame(0x10, 1, 20);
    second.has_system_name = true;
    second.system_name = "leaf-B";
    second.has_system_capabilities = true;
    second.system_capabilities = SystemCapabilities{0x0014, 0x0004};
    table.receive_frame("Ethernet1", second);

    std::vector<NeighborEvent> events = table.take_events();
    CHECK_EQ(events.size(), 2u);
    CHECK_EQ(events[1].type, NeighborChangeType::kUpdated);

    bool saw_name = false;
    bool saw_ttl = false;
    bool saw_caps = false;
    for (const AttributeDiff& diff : events[1].diffs) {
        if (diff.field == "systemName") {
            saw_name = true;
            CHECK_EQ(diff.old_value, "leaf-A");
            CHECK_EQ(diff.new_value, "leaf-B");
        }
        if (diff.field == "ttlSeconds") {
            saw_ttl = true;
            CHECK_EQ(diff.old_value, "10");
            CHECK_EQ(diff.new_value, "20");
        }
        if (diff.field == "systemCapabilities") {
            saw_caps = true;
        }
    }
    CHECK(saw_name);
    CHECK(saw_ttl);
    CHECK(saw_caps);

    Neighbor neighbor;
    CHECK(table.lookup("Ethernet1", MakeNeighborKey(0x10, 1), neighbor));
    CHECK_EQ(neighbor.frame.system_name, "leaf-B");

    // An unchanged frame refreshes expiry but produces an empty diff list.
    clock.advance(1000);
    table.receive_frame("Ethernet1", second);
    NeighborEvent refreshed = table.take_events().back();
    CHECK_EQ(refreshed.type, NeighborChangeType::kUpdated);
    CHECK(refreshed.diffs.empty());
    CHECK(table.lookup("Ethernet1", MakeNeighborKey(0x10, 1), neighbor));
    CHECK_EQ(neighbor.last_seen, 1000u);
}

TEST_CASE(MalformedFramesNeverMutateTable) {
    VirtualClock clock;
    AdjacencyTable table(clock);

    Bytes malformed;
    put_tlv(malformed, 2, {7, 'p'});
    put_tlv(malformed, 1, {4, 1, 2, 3, 4, 5, 6});
    put_tlv(malformed, 3, {0, 10});
    put_end(malformed);

    ReceiveResult result = table.receive("Ethernet1", malformed);
    CHECK(!result.accepted);
    CHECK_EQ(result.decode_error, DecodeError::kMissingChassisId);
    CHECK_EQ(table.neighbor_count("Ethernet1"), 0u);

    table.receive("Ethernet1", EncodeNeighbor(0x10, 1));
    Bytes truncated(EncodeNeighbor(0x20, 2));
    truncated.resize(3);
    ReceiveResult truncated_result =
        table.receive("Ethernet1", truncated);
    CHECK(!truncated_result.accepted);
    CHECK_EQ(table.neighbor_count("Ethernet1"), 1u);
    CHECK_EQ(table.stats("Ethernet1").frames_rejected_malformed, 2u);
}

TEST_CASE(PerPortConfigurationOverridesDefaults) {
    VirtualClock clock;
    AdjacencyTable table(clock, 5);
    PortConfig config;
    config.max_neighbors = 1;
    config.overflow_policy = OverflowPolicy::kRejectNew;
    table.configure_port("Ethernet9", config);

    table.receive_frame("Ethernet9", MakeNeighborFrame(0x10, 1));
    ReceiveResult rejected =
        table.receive_frame("Ethernet9", MakeNeighborFrame(0x20, 2));
    CHECK(!rejected.accepted);
    CHECK(rejected.overflow);
    CHECK_EQ(table.neighbor_count("Ethernet9"), 1u);

    table.receive_frame("Ethernet8", MakeNeighborFrame(0x10, 1));
    table.receive_frame("Ethernet8", MakeNeighborFrame(0x20, 2));
    CHECK_EQ(table.neighbor_count("Ethernet8"), 2u);
}

RUN_TESTS()
