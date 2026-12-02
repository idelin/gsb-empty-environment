#include "pimsm/pim_sm.hpp"

#include <iostream>
#include <vector>

using namespace pimsm;

namespace {

int failures = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            std::cerr << "CHECK failed: " << #condition << " at " << __FILE__ << ':' << __LINE__ \
                      << '\n';                                                                   \
            ++failures;                                                                          \
        }                                                                                        \
    } while (0)

UnicastRoute static_route(Ipv4 destination, uint8_t length, Ipv4 next_hop,
                          InterfaceId iface, uint32_t preference, uint32_t metric) {
    return UnicastRoute{destination, length, next_hop, iface, preference, metric, "static"};
}

int test_rpf_longest_prefix() {
    UnicastRoutingTable table;
    table.add_route(static_route(make_ipv4(10, 0, 0, 0), 8, make_ipv4(10, 1, 1, 1), 1, 100, 1));
    table.add_route(static_route(make_ipv4(10, 0, 0, 0), 24, make_ipv4(10, 2, 2, 2), 2, 100, 5));
    table.add_route(static_route(make_ipv4(10, 0, 0, 1), 32, make_ipv4(10, 3, 3, 3), 3, 10, 1));

    RpfResult result = table.rpf(make_ipv4(10, 0, 0, 10));
    CHECK(result.valid);
    CHECK(result.interface == 2);
    CHECK(result.neighbor == make_ipv4(10, 2, 2, 2));
    CHECK(!result.connected);

    result = table.rpf(make_ipv4(10, 0, 0, 1));
    CHECK(result.valid);
    CHECK(result.interface == 3);
    CHECK(result.neighbor == make_ipv4(10, 3, 3, 3));
    CHECK(result.preference == 10);

    result = table.rpf(make_ipv4(192, 168, 1, 1));
    CHECK(!result.valid);
    return 0;
}

int test_assert_metric_ordering() {
    AssertMetric spt{false, 100, 10, make_ipv4(10, 0, 0, 1)};
    AssertMetric rpt{true, 100, 1, make_ipv4(10, 0, 0, 9)};
    CHECK(assert_metric_better(spt, rpt));

    AssertMetric low_preference{false, 90, 100, make_ipv4(10, 0, 0, 1)};
    AssertMetric high_preference{false, 100, 1, make_ipv4(10, 0, 0, 255)};
    CHECK(assert_metric_better(low_preference, high_preference));

    AssertMetric low_metric{false, 100, 4, make_ipv4(10, 0, 0, 1)};
    AssertMetric high_metric{false, 100, 5, make_ipv4(10, 0, 0, 255)};
    CHECK(assert_metric_better(low_metric, high_metric));

    AssertMetric low_ip{false, 100, 5, make_ipv4(192, 0, 2, 1)};
    AssertMetric high_ip{false, 100, 5, make_ipv4(192, 0, 2, 9)};
    CHECK(assert_metric_better(high_ip, low_ip));
    CHECK(compare_assert_metric(low_ip, high_ip) > 0);
    return 0;
}

int test_strict_rpf_data_and_assert_trigger() {
    const Ipv4 group = make_ipv4(239, 1, 1, 1);
    const Ipv4 source = make_ipv4(10, 0, 0, 10);
    const Ipv4 rp = make_ipv4(10, 255, 0, 2);

    TimerProfile timers;
    RouterConfig config{"rpf-router", make_ipv4(10, 255, 0, 1), 0, timers};
    PimRouter router(config);
    router.add_interface(InterfaceConfig{1, "uplink", make_ipv4(192, 0, 2, 1), 24});
    router.add_interface(InterfaceConfig{2, "lan", make_ipv4(10, 0, 0, 1), 24});
    router.replace_routes({static_route(rp, 32, make_ipv4(192, 0, 2, 2), 1, 100, 1)});
    router.set_rp_mappings({RpMapping{make_ipv4(239, 1, 1, 0), 24, rp, 0}});
    router.add_local_receiver(2, group);
    CHECK(!router.drain_actions().empty());

    DataPacket good;
    good.group = group;
    good.source = source;
    good.sequence = 1;
    good.ingress_interface = 1;
    good.ingress_neighbor = make_ipv4(192, 0, 2, 2);
    DataForwardResult result = router.receive_data(good, 0);
    CHECK(result.accepted);
    CHECK(result.used_shared_tree);
    CHECK(result.egress_interfaces == std::vector<InterfaceId>{2});

    DataPacket wrong_neighbor = good;
    wrong_neighbor.sequence = 2;
    wrong_neighbor.ingress_neighbor = make_ipv4(192, 0, 2, 99);
    result = router.receive_data(wrong_neighbor, 0);
    CHECK(!result.accepted);
    CHECK(router.stats().rpf_failures >= 1);

    DataPacket wrong_interface = good;
    wrong_interface.sequence = 3;
    wrong_interface.ingress_interface = 2;
    result = router.receive_data(wrong_interface, 0);
    CHECK(!result.accepted);
    bool sent_assert = false;
    for (const ControlAction& action : router.drain_actions()) {
        if (action.kind == ControlAction::Kind::PimMessage &&
            action.pim.type == PimMessage::Type::Assert)
            sent_assert = true;
    }
    CHECK(sent_assert);
    return 0;
}

int test_join_prune_timer_expiry_and_refresh() {
    const Ipv4 group = make_ipv4(239, 1, 1, 1);
    const Ipv4 rp = make_ipv4(10, 255, 0, 2);

    TimerProfile timers;
    timers.join_hold_ms = 1000;
    timers.join_refresh_ms = 100;
    RouterConfig config{"timer-router", make_ipv4(10, 255, 0, 1), 0, timers};
    PimRouter router(config);
    router.add_interface(InterfaceConfig{1, "uplink", make_ipv4(192, 0, 2, 1), 24});
    router.add_interface(InterfaceConfig{2, "lan", make_ipv4(10, 0, 0, 1), 24});
    router.replace_routes({static_route(rp, 32, make_ipv4(192, 0, 2, 2), 1, 100, 1)});
    router.set_rp_mappings({RpMapping{make_ipv4(239, 1, 1, 0), 24, rp, 0}});
    router.add_local_receiver(2, group);
    router.drain_actions();

    PimMessage join;
    join.type = PimMessage::Type::JoinPrune;
    join.ingress_interface = 1;
    join.source_address = make_ipv4(192, 0, 2, 2);
    join.join_prune.upstream_neighbor = make_ipv4(192, 0, 2, 1);
    join.join_prune.hold_ms = 1000;
    join.join_prune.joins.push_back(JoinPruneEntry::shared_join(group));
    router.receive_pim(join, 0);

    bool found_pim_join = false;
    for (const DownstreamView& view : router.downstream_states()) {
        if (view.kind == JoinEntryKind::SharedStarG && view.tree.group == group &&
            view.interface == 1) {
            found_pim_join = true;
            CHECK(view.expires_at == 1000);
        }
    }
    CHECK(found_pim_join);

    router.tick(999);
    bool refreshed = false;
    for (const ControlAction& action : router.drain_actions()) {
        if (action.pim.type == PimMessage::Type::JoinPrune &&
            !action.pim.join_prune.joins.empty())
            refreshed = true;
    }
    CHECK(refreshed);

    router.tick(1000);
    bool expired = true;
    for (const DownstreamView& view : router.downstream_states()) {
        if (view.kind == JoinEntryKind::SharedStarG && view.interface == 1)
            expired = false;
    }
    CHECK(expired);
    return 0;
}

int test_assert_ip_tiebreak_state() {
    const Ipv4 group = make_ipv4(239, 1, 1, 1);
    const Ipv4 source = make_ipv4(10, 0, 0, 10);

    TimerProfile timers;
    RouterConfig loser_config{"lower-ip", make_ipv4(192, 0, 2, 1), 0, timers};
    PimRouter lower(loser_config);
    lower.add_interface(InterfaceConfig{1, "eth0", make_ipv4(192, 0, 2, 1), 24});
    lower.replace_routes(
        {static_route(source, 32, make_ipv4(192, 0, 2, 2), 1, 100, 5)});

    PimMessage incoming;
    incoming.type = PimMessage::Type::Assert;
    incoming.ingress_interface = 1;
    incoming.source_address = make_ipv4(192, 0, 2, 9);
    incoming.assert_message.group = group;
    incoming.assert_message.source = source;
    incoming.assert_message.sender_address = make_ipv4(192, 0, 2, 9);
    incoming.assert_message.assert_address = make_ipv4(192, 0, 2, 9);
    incoming.assert_message.rpt_bit = false;
    incoming.assert_message.metric_preference = 100;
    incoming.assert_message.route_metric = 5;
    lower.receive_pim(incoming, 0);

    bool lower_lost = false;
    for (const AssertView& view : lower.assert_states()) {
        if (view.interface == 1 && view.tree.source == source) {
            lower_lost = view.phase == AssertPhase::Lost &&
                         view.winner == make_ipv4(192, 0, 2, 9);
        }
    }
    CHECK(lower_lost);

    RouterConfig winner_config{"higher-ip", make_ipv4(192, 0, 2, 20), 0, timers};
    PimRouter higher(winner_config);
    higher.add_interface(InterfaceConfig{1, "eth0", make_ipv4(192, 0, 2, 20), 24});
    higher.replace_routes(
        {static_route(source, 32, make_ipv4(192, 0, 2, 2), 1, 100, 5)});
    higher.receive_pim(incoming, 0);
    bool higher_won = false;
    bool replied = false;
    for (const AssertView& view : higher.assert_states()) {
        if (view.interface == 1 && view.tree.source == source)
            higher_won = view.phase == AssertPhase::Won;
    }
    for (const ControlAction& action : higher.drain_actions())
        if (action.pim.type == PimMessage::Type::Assert) replied = true;
    CHECK(higher_won);
    CHECK(replied);
    return 0;
}

int test_spt_switch_emits_rpt_prune() {
    const Ipv4 group = make_ipv4(239, 1, 1, 1);
    const Ipv4 source = make_ipv4(10, 0, 0, 10);
    const Ipv4 rp = make_ipv4(10, 255, 0, 2);
    const TreeKey source_key{group, source};

    TimerProfile timers;
    PimRouter router(RouterConfig{"switch-lhr", make_ipv4(10, 255, 0, 3), 0, timers});
    router.add_interface(InterfaceConfig{1, "rp-uplink", make_ipv4(10, 2, 0, 3), 24});
    router.add_interface(InterfaceConfig{2, "spt-uplink", make_ipv4(10, 2, 1, 3), 24});
    router.add_interface(InterfaceConfig{3, "lan", make_ipv4(10, 5, 0, 3), 24});
    router.replace_routes({
        static_route(rp, 32, make_ipv4(10, 2, 0, 2), 1, 100, 10),
        static_route(make_ipv4(10, 0, 0, 0), 24, make_ipv4(10, 2, 1, 4), 2, 100, 12),
    });
    router.set_rp_mappings({RpMapping{make_ipv4(239, 1, 1, 0), 24, rp, 0}});
    router.add_local_receiver(3, group);
    router.drain_actions();

    DataPacket shared_packet;
    shared_packet.group = group;
    shared_packet.source = source;
    shared_packet.sequence = 1;
    shared_packet.ingress_interface = 1;
    shared_packet.ingress_neighbor = make_ipv4(10, 2, 0, 2);
    DataForwardResult shared_result = router.receive_data(shared_packet, 0);
    CHECK(shared_result.accepted);
    CHECK(shared_result.used_shared_tree);
    CHECK(shared_result.egress_interfaces == std::vector<InterfaceId>{3});

    bool sent_source_join = false;
    for (const ControlAction& action : router.drain_actions()) {
        if (action.pim.type == PimMessage::Type::JoinPrune) {
            for (const JoinPruneEntry& entry : action.pim.join_prune.joins) {
                if (entry.kind() == JoinEntryKind::SourceSG) sent_source_join = true;
            }
        }
    }
    CHECK(sent_source_join);

    DataPacket spt_packet = shared_packet;
    spt_packet.sequence = 2;
    spt_packet.ingress_interface = 2;
    spt_packet.ingress_neighbor = make_ipv4(10, 2, 1, 4);
    DataForwardResult switch_result = router.receive_data(spt_packet, 1000);
    CHECK(switch_result.accepted);
    CHECK(switch_result.used_source_tree);
    CHECK(switch_result.egress_interfaces == std::vector<InterfaceId>{3});

    bool sent_rpt_prune = false;
    for (const ControlAction& action : router.drain_actions()) {
        if (action.kind != ControlAction::Kind::PimMessage ||
            action.pim.type != PimMessage::Type::JoinPrune)
            continue;
        CHECK(action.egress_interface == 1);
        CHECK(action.pim.join_prune.upstream_neighbor == make_ipv4(10, 2, 0, 2));
        for (const JoinPruneEntry& entry : action.pim.join_prune.prunes) {
            if (entry.kind() == JoinEntryKind::RptPruneSG && entry.group == group &&
                entry.source == source)
                sent_rpt_prune = true;
        }
    }
    CHECK(sent_rpt_prune);

    bool source_active = false;
    for (const UpstreamView& view : router.upstream_states()) {
        if (view.tree == source_key && !view.rpt_prune_tree)
            source_active = view.source_active && view.rpf_interface == 2 &&
                            view.rpf_neighbor == make_ipv4(10, 2, 1, 4);
    }
    CHECK(source_active);

    std::vector<FibEntryView> fib = router.fib();
    const FibEntryView* source_fib = nullptr;
    for (const FibEntryView& entry : fib) {
        if (entry.key == source_key) source_fib = &entry;
    }
    CHECK(source_fib != nullptr);
    if (source_fib != nullptr) {
        CHECK(source_fib->incoming_interface == 2);
        CHECK(source_fib->rpf_neighbor == make_ipv4(10, 2, 1, 4));
        CHECK(source_fib->outgoing_interfaces == std::vector<InterfaceId>{3});
    }

    DataPacket stale_shared_packet = shared_packet;
    stale_shared_packet.sequence = 3;
    DataForwardResult stale_result = router.receive_data(stale_shared_packet, 1000);
    CHECK(!stale_result.accepted);
    CHECK(router.stats().rpf_failures >= 1);
    return 0;
}

}  // namespace

int main() {
    test_rpf_longest_prefix();
    test_assert_metric_ordering();
    test_strict_rpf_data_and_assert_trigger();
    test_join_prune_timer_expiry_and_refresh();
    test_assert_ip_tiebreak_state();
    test_spt_switch_emits_rpt_prune();

    if (failures != 0) {
        std::cerr << failures << " unit check(s) failed\n";
        return 1;
    }
    std::cout << "pim_unit_test: all checks passed\n";
    return 0;
}
