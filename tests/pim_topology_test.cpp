#include "pimsm/pim_sm.hpp"

#include <algorithm>
#include <deque>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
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

struct HostNode {
    std::string name;
    Ipv4 address = 0;
    std::vector<uint64_t> received_sequences;
};

struct RouterNode {
    std::string name;
    std::unique_ptr<PimRouter> router;
    std::map<InterfaceId, Ipv4> interface_addresses;
};

struct Endpoint {
    bool is_router = false;
    size_t node = 0;
    InterfaceId interface = 0;
    Ipv4 address = 0;
};

struct Link {
    size_t id = 0;
    std::vector<Endpoint> endpoints;
    bool up = true;
};

struct PimDeliveryJob {
    size_t router = 0;
    PimMessage message;
};

struct DataDeliveryJob {
    size_t router = 0;
    DataPacket packet;
};

struct ActionJob {
    size_t router = 0;
    ControlAction action;
};

struct HostDeliveryRecord {
    uint64_t sequence = 0;
    size_t host = 0;
    size_t router = 0;
    InterfaceId interface = 0;
};

class NetworkSimulation {
public:
    std::vector<RouterNode> routers;
    std::vector<HostNode> hosts;
    std::vector<Link> links;
    std::vector<HostDeliveryRecord> host_deliveries;

    size_t add_router(const std::string& name, Ipv4 primary, const TimerProfile& timers) {
        RouterNode node;
        node.name = name;
        RouterConfig config{name, primary, 0, timers};
        node.router = std::make_unique<PimRouter>(config);
        routers.push_back(std::move(node));
        return routers.size() - 1;
    }

    void add_interface(size_t router, InterfaceId id, const std::string& name,
                       Ipv4 address, uint8_t prefix_length = 24, bool enabled = true) {
        InterfaceConfig config{id, name, address, prefix_length, true, true, enabled};
        routers[router].router->add_interface(config);
        routers[router].interface_addresses[id] = address;
    }

    size_t add_host(const std::string& name, Ipv4 address) {
        HostNode host;
        host.name = name;
        host.address = address;
        hosts.push_back(std::move(host));
        return hosts.size() - 1;
    }

    size_t add_link(std::vector<Endpoint> endpoints, bool up = true) {
        Link link;
        link.id = links.size();
        link.endpoints = std::move(endpoints);
        link.up = up;
        links.push_back(std::move(link));
        for (const Endpoint& endpoint : links.back().endpoints) {
            if (endpoint.is_router)
                interface_links[{endpoint.node, endpoint.interface}] = links.back().id;
        }
        return links.size() - 1;
    }

    Endpoint router_endpoint(size_t router, InterfaceId interface) const {
        return Endpoint{true, router, interface,
                        routers[router].interface_addresses.at(interface)};
    }

    Endpoint host_endpoint(size_t host) const {
        return Endpoint{false, host, 0, hosts[host].address};
    }

    Link* link_for_interface(size_t router, InterfaceId interface) {
        auto it = interface_links.find({router, interface});
        if (it == interface_links.end()) return nullptr;
        return &links[it->second];
    }

    size_t find_router_by_address(Ipv4 address) const {
        for (size_t i = 0; i < routers.size(); ++i) {
            if (routers[i].router->has_address(address)) return i;
        }
        return static_cast<size_t>(-1);
    }

    void inject_data(size_t router, const DataPacket& packet) {
        data_jobs.push_back(DataDeliveryJob{router, packet});
    }

    void pump(TimeMs now) {
        drain_all_actions();
        while (!action_jobs.empty() || !pim_jobs.empty() || !data_jobs.empty()) {
            while (!action_jobs.empty()) {
                ActionJob job = std::move(action_jobs.front());
                action_jobs.pop_front();
                handle_action(job, now);
            }

            while (!pim_jobs.empty()) {
                PimDeliveryJob job = std::move(pim_jobs.front());
                pim_jobs.pop_front();
                routers[job.router].router->receive_pim(job.message, now);
                enqueue_actions(job.router);
            }

            while (!data_jobs.empty()) {
                DataDeliveryJob job = std::move(data_jobs.front());
                data_jobs.pop_front();
                process_data_job(job, now);
            }
        }
    }

    void advance(TimeMs target_time, TimeMs step = 1000) {
        for (TimeMs time = step; time <= target_time; time += step) {
            for (RouterNode& node : routers) node.router->tick(time);
            pump(time);
        }
    }

    void clear_host_counts() {
        for (HostNode& host : hosts) host.received_sequences.clear();
        host_deliveries.clear();
    }

private:
    std::map<std::pair<size_t, InterfaceId>, size_t> interface_links;
    std::deque<ActionJob> action_jobs;
    std::deque<PimDeliveryJob> pim_jobs;
    std::deque<DataDeliveryJob> data_jobs;

    void enqueue_actions(size_t router) {
        for (ControlAction& action : routers[router].router->drain_actions())
            action_jobs.push_back(ActionJob{router, std::move(action)});
    }

    void drain_all_actions() {
        for (size_t i = 0; i < routers.size(); ++i) enqueue_actions(i);
    }

    void handle_action(const ActionJob& job, TimeMs now) {
        const ControlAction& action = job.action;
        if (action.kind == ControlAction::Kind::PimMessage) {
            deliver_pim(job.router, action);
        } else if (action.kind == ControlAction::Kind::Register) {
            deliver_register(action, now);
        } else if (action.kind == ControlAction::Kind::RegisterStop) {
            const RegisterMessage& stop = action.register_message;
            size_t target = find_router_by_address(stop.originator);
            if (target != static_cast<size_t>(-1)) {
                routers[target].router->receive_register_stop(stop, now);
                enqueue_actions(target);
            }
        }
    }

    void deliver_pim(size_t source_router, const ControlAction& action) {
        Link* link = link_for_interface(source_router, action.egress_interface);
        if (link == nullptr || !link->up) return;
        Ipv4 sender_address =
            routers[source_router].interface_addresses.at(action.egress_interface);

        for (const Endpoint& endpoint : link->endpoints) {
            if (!endpoint.is_router || endpoint.node == source_router) continue;
            PimMessage message = action.pim;
            message.ingress_interface = endpoint.interface;
            message.source_address = sender_address;
            pim_jobs.push_back(PimDeliveryJob{endpoint.node, std::move(message)});
        }
    }

    void deliver_register(const ControlAction& action, TimeMs now) {
        const RegisterMessage& registration = action.register_message;
        size_t target = find_router_by_address(registration.rp);
        if (target == static_cast<size_t>(-1)) return;

        DataForwardResult result =
            routers[target].router->receive_register(registration, now);
        enqueue_actions(target);
        forward_data_result(target, registration.packet, result);
    }

    void process_data_job(const DataDeliveryJob& job, TimeMs now) {
        DataForwardResult result =
            routers[job.router].router->receive_data(job.packet, now);
        enqueue_actions(job.router);
        forward_data_result(job.router, job.packet, result);
    }

    void forward_data_result(size_t source_router, const DataPacket& packet,
                             const DataForwardResult& result) {
        for (InterfaceId egress : result.egress_interfaces) {
            Link* link = link_for_interface(source_router, egress);
            if (link == nullptr || !link->up) continue;
            Ipv4 sender_address = routers[source_router].interface_addresses.at(egress);

            for (const Endpoint& endpoint : link->endpoints) {
                if (endpoint.is_router) {
                    if (endpoint.node == source_router) continue;
                    DataPacket copy = packet;
                    copy.ingress_interface = endpoint.interface;
                    copy.ingress_neighbor = sender_address;
                    data_jobs.push_back(DataDeliveryJob{endpoint.node, std::move(copy)});
                } else {
                    hosts[endpoint.node].received_sequences.push_back(packet.sequence);
                    host_deliveries.push_back(
                        HostDeliveryRecord{packet.sequence, endpoint.node, source_router, egress});
                }
            }
        }
    }
};

UnicastRoute connected_route(Ipv4 network, uint8_t length, InterfaceId iface,
                            uint32_t metric = 0) {
    return UnicastRoute{network, length, 0, iface, 0, metric, "connected"};
}

UnicastRoute unicast_route(Ipv4 destination, uint8_t length, Ipv4 next_hop,
                          InterfaceId iface, uint32_t preference, uint32_t metric) {
    return UnicastRoute{destination, length, next_hop, iface, preference, metric, "static"};
}

bool downstream_has(const PimRouter& router, JoinEntryKind kind, const TreeKey& key,
                   InterfaceId interface) {
    for (const DownstreamView& view : router.downstream_states()) {
        if (view.kind == kind && view.tree == key && view.interface == interface)
            return true;
    }
    return false;
}

bool upstream_matches(const PimRouter& router, const TreeKey& key, InterfaceId interface,
                      Ipv4 neighbor, bool rpt_tree = false) {
    for (const UpstreamView& view : router.upstream_states()) {
        if (!(view.tree == key) || view.rpt_prune_tree != rpt_tree) continue;
        return view.rpf_interface == interface && view.rpf_neighbor == neighbor;
    }
    return false;
}

std::optional<AssertView> find_assert_view(const PimRouter& router, AssertContext context,
                                           const TreeKey& key, InterfaceId interface) {
    std::vector<AssertView> views = router.assert_states();
    for (const AssertView& view : views) {
        if (view.context == context && view.tree == key && view.interface == interface)
            return view;
    }
    return std::nullopt;
}

std::optional<FibEntryView> find_fib_view(const PimRouter& router, const TreeKey& key) {
    std::vector<FibEntryView> views = router.fib();
    for (const FibEntryView& view : views) {
        if (view.key == key) return view;
    }
    return std::nullopt;
}

void settle_lan_assert(NetworkSimulation& net, size_t r3, size_t r5, size_t r6,
                       const TreeKey& source_key, TimeMs now) {
    net.routers[r3].router->request_assert(AssertContext::SourceTree, source_key.group,
                                           source_key.source, 3, now);
    net.routers[r5].router->request_assert(AssertContext::SourceTree, source_key.group,
                                           source_key.source, 2, now);
    net.routers[r6].router->request_assert(AssertContext::SourceTree, source_key.group,
                                           source_key.source, 2, now);
    net.pump(now);
}

void send_traffic_round(NetworkSimulation& net, size_t source_router, uint64_t sequence,
                        Ipv4 group, Ipv4 source, InterfaceId source_ingress,
                        Ipv4 source_neighbor, TimeMs now) {
    DataPacket packet;
    packet.group = group;
    packet.source = source;
    packet.sequence = sequence;
    packet.ingress_interface = source_ingress;
    packet.ingress_neighbor = source_neighbor;
    net.inject_data(source_router, packet);
    net.pump(now);
}

int run_topology_scenario() {
    const Ipv4 G = make_ipv4(239, 1, 1, 1);
    const Ipv4 S = make_ipv4(10, 0, 0, 10);
    const Ipv4 R1_ID = make_ipv4(10, 255, 0, 1);
    const Ipv4 R2_ID = make_ipv4(10, 255, 0, 2);
    const Ipv4 R3_ID = make_ipv4(10, 255, 0, 3);
    const Ipv4 R4_ID = make_ipv4(10, 255, 0, 4);
    const Ipv4 R5_ID = make_ipv4(10, 255, 0, 5);
    const Ipv4 R6_ID = make_ipv4(10, 255, 0, 6);
    const TreeKey shared_key{G, 0};
    const TreeKey source_key{G, S};

    TimerProfile timers;
    timers.join_hold_ms = 3000;
    timers.join_refresh_ms = 1000;
    timers.assert_hold_ms = 5000;
    timers.assert_refresh_ms = 1000;
    timers.neighbor_hold_ms = 10000;

    NetworkSimulation net;
    net.routers.reserve(8);
    net.hosts.reserve(4);
    net.links.reserve(12);

    const size_t R1 = net.add_router("R1-source-first-hop", R1_ID, timers);
    const size_t R2 = net.add_router("R2-original-RP", R2_ID, timers);
    const size_t R3 = net.add_router("R3-lan-winner-a", R3_ID, timers);
    const size_t R4 = net.add_router("R4-SPT-core", R4_ID, timers);
    const size_t R5 = net.add_router("R5-rp-branch-b", R5_ID, timers);
    const size_t R6 = net.add_router("R6-spt-branch-c", R6_ID, timers);

    net.add_interface(R1, 1, "eth0-source", make_ipv4(10, 0, 0, 1));
    net.add_interface(R1, 2, "eth1-to-R2", make_ipv4(10, 1, 0, 1));
    net.add_interface(R1, 3, "eth2-to-R4", make_ipv4(10, 1, 1, 1));
    net.add_interface(R1, 100, "lo0", R1_ID, 32);

    net.add_interface(R2, 1, "eth0-to-R1", make_ipv4(10, 1, 0, 2));
    net.add_interface(R2, 2, "eth1-to-R3", make_ipv4(10, 2, 0, 2));
    net.add_interface(R2, 3, "eth2-to-R5", make_ipv4(10, 3, 0, 2));
    net.add_interface(R2, 4, "eth3-to-R6", make_ipv4(10, 8, 0, 2));
    net.add_interface(R2, 100, "lo0", R2_ID, 32);

    net.add_interface(R3, 1, "eth0-to-R2", make_ipv4(10, 2, 0, 3));
    net.add_interface(R3, 2, "eth1-to-R4", make_ipv4(10, 2, 1, 3));
    net.add_interface(R3, 3, "eth2-lan", make_ipv4(10, 5, 0, 3));
    net.add_interface(R3, 100, "lo0", R3_ID, 32);

    net.add_interface(R4, 1, "eth0-to-R1", make_ipv4(10, 1, 1, 4));
    net.add_interface(R4, 2, "eth1-to-R3", make_ipv4(10, 2, 1, 4));
    net.add_interface(R4, 3, "eth2-to-R6", make_ipv4(10, 3, 1, 4));
    net.add_interface(R4, 100, "lo0", R4_ID, 32);

    net.add_interface(R5, 1, "eth0-to-R2", make_ipv4(10, 3, 0, 5));
    net.add_interface(R5, 2, "eth1-lan", make_ipv4(10, 5, 0, 5));
    net.add_interface(R5, 3, "eth2-H2", make_ipv4(10, 6, 0, 5));
    net.add_interface(R5, 100, "lo0", R5_ID, 32);

    net.add_interface(R6, 1, "eth0-to-R4", make_ipv4(10, 3, 1, 6));
    net.add_interface(R6, 2, "eth1-lan", make_ipv4(10, 5, 0, 6));
    net.add_interface(R6, 3, "eth2-H3", make_ipv4(10, 7, 0, 6));
    net.add_interface(R6, 4, "eth3-to-R2", make_ipv4(10, 8, 0, 6));
    net.add_interface(R6, 100, "lo0", R6_ID, 32);

    const size_t H_SOURCE = net.add_host("source", S);
    const size_t H1 = net.add_host("lan-receiver", make_ipv4(10, 5, 0, 100));
    const size_t H2 = net.add_host("branch-H2", make_ipv4(10, 6, 0, 100));
    const size_t H3 = net.add_host("branch-H3", make_ipv4(10, 7, 0, 100));

    net.add_link({net.router_endpoint(R1, 1), net.host_endpoint(H_SOURCE)});
    net.add_link({net.router_endpoint(R1, 2), net.router_endpoint(R2, 1)});
    net.add_link({net.router_endpoint(R2, 2), net.router_endpoint(R3, 1)});
    net.add_link({net.router_endpoint(R2, 3), net.router_endpoint(R5, 1)});
    net.add_link({net.router_endpoint(R2, 4), net.router_endpoint(R6, 4)});
    net.add_link({net.router_endpoint(R1, 3), net.router_endpoint(R4, 1)});
    const size_t link_r3_r4 =
        net.add_link({net.router_endpoint(R4, 2), net.router_endpoint(R3, 2)});
    net.add_link({net.router_endpoint(R4, 3), net.router_endpoint(R6, 1)});
    net.add_link({net.router_endpoint(R3, 3), net.router_endpoint(R5, 2),
                  net.router_endpoint(R6, 2), net.host_endpoint(H1)});
    net.add_link({net.router_endpoint(R5, 3), net.host_endpoint(H2)});
    net.add_link({net.router_endpoint(R6, 3), net.host_endpoint(H3)});

    net.routers[R1].router->replace_routes({
        connected_route(make_ipv4(10, 0, 0, 0), 24, 1),
        connected_route(make_ipv4(10, 1, 0, 0), 24, 2),
        connected_route(make_ipv4(10, 1, 1, 0), 24, 3),
        connected_route(R1_ID, 32, 100),
        unicast_route(R2_ID, 32, make_ipv4(10, 1, 0, 2), 2, 100, 1),
        unicast_route(R1_ID, 32, 0, 100, 0, 0),
    });

    net.routers[R2].router->replace_routes({
        connected_route(make_ipv4(10, 1, 0, 0), 24, 1),
        connected_route(make_ipv4(10, 2, 0, 0), 24, 2),
        connected_route(make_ipv4(10, 3, 0, 0), 24, 3),
        connected_route(make_ipv4(10, 8, 0, 0), 24, 4),
        connected_route(R2_ID, 32, 100),
        unicast_route(make_ipv4(10, 0, 0, 0), 24, make_ipv4(10, 1, 0, 1), 1, 100, 10),
        unicast_route(R1_ID, 32, make_ipv4(10, 1, 0, 1), 1, 100, 1),
    });

    net.routers[R3].router->replace_routes({
        connected_route(make_ipv4(10, 2, 0, 0), 24, 1),
        connected_route(make_ipv4(10, 2, 1, 0), 24, 2),
        connected_route(make_ipv4(10, 5, 0, 0), 24, 3),
        connected_route(R3_ID, 32, 100),
        unicast_route(R2_ID, 32, make_ipv4(10, 2, 0, 2), 1, 100, 10),
        unicast_route(make_ipv4(10, 0, 0, 0), 24, make_ipv4(10, 2, 1, 4), 2, 100, 12),
        unicast_route(R1_ID, 32, make_ipv4(10, 2, 0, 2), 1, 100, 11),
    });

    net.routers[R4].router->replace_routes({
        connected_route(make_ipv4(10, 1, 1, 0), 24, 1),
        connected_route(make_ipv4(10, 2, 1, 0), 24, 2),
        connected_route(make_ipv4(10, 3, 1, 0), 24, 3),
        connected_route(R4_ID, 32, 100),
        unicast_route(R2_ID, 32, make_ipv4(10, 1, 1, 1), 1, 100, 10),
        unicast_route(make_ipv4(10, 0, 0, 0), 24, make_ipv4(10, 1, 1, 1), 1, 100, 5),
        unicast_route(R1_ID, 32, make_ipv4(10, 1, 1, 1), 1, 100, 1),
    });

    net.routers[R5].router->replace_routes({
        connected_route(make_ipv4(10, 3, 0, 0), 24, 1),
        connected_route(make_ipv4(10, 5, 0, 0), 24, 2),
        connected_route(make_ipv4(10, 6, 0, 0), 24, 3),
        connected_route(R5_ID, 32, 100),
        unicast_route(R2_ID, 32, make_ipv4(10, 3, 0, 2), 1, 100, 5),
        unicast_route(make_ipv4(10, 0, 0, 0), 24, make_ipv4(10, 3, 0, 2), 1, 100, 30),
        unicast_route(R1_ID, 32, make_ipv4(10, 3, 0, 2), 1, 100, 6),
    });

    net.routers[R6].router->replace_routes({
        connected_route(make_ipv4(10, 3, 1, 0), 24, 1),
        connected_route(make_ipv4(10, 5, 0, 0), 24, 2),
        connected_route(make_ipv4(10, 7, 0, 0), 24, 3),
        connected_route(make_ipv4(10, 8, 0, 0), 24, 4),
        connected_route(R6_ID, 32, 100),
        unicast_route(R2_ID, 32, make_ipv4(10, 8, 0, 2), 4, 100, 8),
        unicast_route(make_ipv4(10, 0, 0, 0), 24, make_ipv4(10, 3, 1, 4), 1, 100, 14),
        unicast_route(R1_ID, 32, make_ipv4(10, 8, 0, 2), 4, 100, 9),
    });

    std::vector<RpMapping> original_rp{{make_ipv4(239, 1, 1, 0), 24, R2_ID, 0}};
    for (RouterNode& node : net.routers) node.router->set_rp_mappings(original_rp);

    net.routers[R3].router->add_local_receiver(3, G);
    net.routers[R5].router->add_local_receiver(2, G);
    net.routers[R5].router->add_local_receiver(3, G);
    net.routers[R6].router->add_local_receiver(2, G);
    net.routers[R6].router->add_local_receiver(3, G);
    net.pump(0);

    // Shared-tree control plane must use strict RPF interfaces/neighbors to RP.
    CHECK(downstream_has(*net.routers[R2].router, JoinEntryKind::SharedStarG, shared_key, 2));
    CHECK(downstream_has(*net.routers[R2].router, JoinEntryKind::SharedStarG, shared_key, 3));
    CHECK(downstream_has(*net.routers[R2].router, JoinEntryKind::SharedStarG, shared_key, 4));
    CHECK(upstream_matches(*net.routers[R3].router, shared_key, 1,
                           make_ipv4(10, 2, 0, 2)));
    CHECK(upstream_matches(*net.routers[R5].router, shared_key, 1,
                           make_ipv4(10, 3, 0, 2)));
    CHECK(upstream_matches(*net.routers[R6].router, shared_key, 4,
                           make_ipv4(10, 8, 0, 2)));

    // Warm up Register, shared delivery, SPT Join propagation, switchover and Assert.
    for (uint64_t sequence = 1; sequence <= 8; ++sequence) {
        send_traffic_round(net, R1, sequence, G, S, 1, S, 0);
    }
    settle_lan_assert(net, R3, R5, R6, source_key, 0);

    std::optional<AssertView> assert_r3 =
        find_assert_view(*net.routers[R3].router, AssertContext::SourceTree, source_key, 3);
    std::optional<AssertView> assert_r5 =
        find_assert_view(*net.routers[R5].router, AssertContext::SourceTree, source_key, 2);
    std::optional<AssertView> assert_r6 =
        find_assert_view(*net.routers[R6].router, AssertContext::SourceTree, source_key, 2);
    CHECK(assert_r3.has_value() && assert_r3->phase == AssertPhase::Won);
    CHECK(assert_r3.has_value() && assert_r3->winner == R3_ID);
    CHECK(assert_r5.has_value() && assert_r5->phase == AssertPhase::Lost);
    CHECK(assert_r5.has_value() && assert_r5->winner == R3_ID);
    CHECK(assert_r6.has_value() && assert_r6->phase == AssertPhase::Lost);
    CHECK(assert_r6.has_value() && assert_r6->winner == R3_ID);

    std::optional<FibEntryView> fib_r3 = find_fib_view(*net.routers[R3].router, source_key);
    std::optional<FibEntryView> fib_r5 = find_fib_view(*net.routers[R5].router, source_key);
    std::optional<FibEntryView> fib_r6 = find_fib_view(*net.routers[R6].router, source_key);
    CHECK(fib_r3.has_value() &&
          std::find(fib_r3->outgoing_interfaces.begin(), fib_r3->outgoing_interfaces.end(),
                    InterfaceId{3}) != fib_r3->outgoing_interfaces.end());
    CHECK(fib_r5.has_value() &&
          std::find(fib_r5->outgoing_interfaces.begin(), fib_r5->outgoing_interfaces.end(),
                    InterfaceId{2}) == fib_r5->outgoing_interfaces.end());
    CHECK(fib_r6.has_value() &&
          std::find(fib_r6->outgoing_interfaces.begin(), fib_r6->outgoing_interfaces.end(),
                    InterfaceId{2}) == fib_r6->outgoing_interfaces.end());

    // Steady-state multi-branch traffic: exactly one delivery per packet per receiver.
    net.clear_host_counts();
    constexpr int kMeasuredPackets = 20;
    for (int i = 0; i < kMeasuredPackets; ++i) {
        send_traffic_round(net, R1, 1000 + static_cast<uint64_t>(i), G, S, 1, S, 0);
    }
    CHECK(net.hosts[H1].received_sequences.size() == static_cast<size_t>(kMeasuredPackets));
    CHECK(net.hosts[H2].received_sequences.size() == static_cast<size_t>(kMeasuredPackets));
    CHECK(net.hosts[H3].received_sequences.size() == static_cast<size_t>(kMeasuredPackets));

    std::map<uint64_t, std::set<size_t>> h1_senders;
    std::map<uint64_t, std::set<size_t>> h2_senders;
    std::map<uint64_t, std::set<size_t>> h3_senders;
    for (const HostDeliveryRecord& record : net.host_deliveries) {
        if (record.host == H1) h1_senders[record.sequence].insert(record.router);
        if (record.host == H2) h2_senders[record.sequence].insert(record.router);
        if (record.host == H3) h3_senders[record.sequence].insert(record.router);
    }
    CHECK(h1_senders.size() == static_cast<size_t>(kMeasuredPackets));
    CHECK(h2_senders.size() == static_cast<size_t>(kMeasuredPackets));
    CHECK(h3_senders.size() == static_cast<size_t>(kMeasuredPackets));
    for (const auto& entry : h1_senders) CHECK(entry.second == std::set<size_t>{R3});
    for (const auto& entry : h2_senders) CHECK(entry.second == std::set<size_t>{R5});
    for (const auto& entry : h3_senders) CHECK(entry.second == std::set<size_t>{R6});

    // Fail the R3<->R4 SPT upstream link and move R3's RPF(S) to the R2 path.
    net.links[link_r3_r4].up = false;
    net.routers[R3].router->set_interface_enabled(2, false);
    net.routers[R3].router->replace_routes({
        connected_route(make_ipv4(10, 2, 0, 0), 24, 1),
        connected_route(make_ipv4(10, 5, 0, 0), 24, 3),
        connected_route(R3_ID, 32, 100),
        unicast_route(R2_ID, 32, make_ipv4(10, 2, 0, 2), 1, 100, 10),
        unicast_route(make_ipv4(10, 0, 0, 0), 24, make_ipv4(10, 2, 0, 2), 1, 100, 30),
        unicast_route(R1_ID, 32, make_ipv4(10, 2, 0, 2), 1, 100, 11),
    });
    net.pump(0);
    settle_lan_assert(net, R3, R5, R6, source_key, 0);
    CHECK(find_assert_view(*net.routers[R6].router, AssertContext::SourceTree, source_key, 2)
              .value_or(AssertView{}).phase == AssertPhase::Won);
    CHECK(find_assert_view(*net.routers[R3].router, AssertContext::SourceTree, source_key, 3)
              .value_or(AssertView{}).phase == AssertPhase::Lost);

    // Age Join/Prune and Assert timers so the failed downstream state on R4 expires.
    net.advance(10000, 1000);
    settle_lan_assert(net, R3, R5, R6, source_key, 10000);
    CHECK(upstream_matches(*net.routers[R3].router, source_key, 1,
                           make_ipv4(10, 2, 0, 2), false));
    CHECK(downstream_has(*net.routers[R4].router, JoinEntryKind::SourceSG, source_key, 3));
    CHECK(!downstream_has(*net.routers[R4].router, JoinEntryKind::SourceSG, source_key, 2));

    assert_r3 =
        find_assert_view(*net.routers[R3].router, AssertContext::SourceTree, source_key, 3);
    assert_r5 =
        find_assert_view(*net.routers[R5].router, AssertContext::SourceTree, source_key, 2);
    assert_r6 =
        find_assert_view(*net.routers[R6].router, AssertContext::SourceTree, source_key, 2);
    CHECK(assert_r6.has_value() && assert_r6->phase == AssertPhase::Won &&
          assert_r6->winner == R6_ID);
    CHECK(assert_r3.has_value() && assert_r3->phase == AssertPhase::Lost &&
          assert_r3->winner == R6_ID);
    CHECK(assert_r5.has_value() && assert_r5->phase == AssertPhase::Lost &&
          assert_r5->winner == R6_ID);
    fib_r3 = find_fib_view(*net.routers[R3].router, source_key);
    fib_r6 = find_fib_view(*net.routers[R6].router, source_key);
    CHECK(fib_r3.has_value() &&
          std::find(fib_r3->outgoing_interfaces.begin(), fib_r3->outgoing_interfaces.end(),
                    InterfaceId{3}) == fib_r3->outgoing_interfaces.end());
    CHECK(fib_r6.has_value() &&
          std::find(fib_r6->outgoing_interfaces.begin(), fib_r6->outgoing_interfaces.end(),
                    InterfaceId{2}) != fib_r6->outgoing_interfaces.end());

    net.clear_host_counts();
    for (int i = 0; i < kMeasuredPackets; ++i) {
        send_traffic_round(net, R1, 2000 + static_cast<uint64_t>(i), G, S, 1, S, 10000);
    }
    CHECK(net.hosts[H1].received_sequences.size() == static_cast<size_t>(kMeasuredPackets));
    CHECK(net.hosts[H2].received_sequences.size() == static_cast<size_t>(kMeasuredPackets));
    CHECK(net.hosts[H3].received_sequences.size() == static_cast<size_t>(kMeasuredPackets));
    h1_senders.clear();
    h2_senders.clear();
    h3_senders.clear();
    for (const HostDeliveryRecord& record : net.host_deliveries) {
        if (record.host == H1) h1_senders[record.sequence].insert(record.router);
        if (record.host == H2) h2_senders[record.sequence].insert(record.router);
        if (record.host == H3) h3_senders[record.sequence].insert(record.router);
    }
    for (const auto& entry : h1_senders) CHECK(entry.second == std::set<size_t>{R6});
    for (const auto& entry : h2_senders) CHECK(entry.second == std::set<size_t>{R5});
    for (const auto& entry : h3_senders) CHECK(entry.second == std::set<size_t>{R6});

    // RP mapping moves from R2 loopback to R1 loopback; shared and (S,G,rpt) trees rebuild.
    std::vector<RpMapping> new_rp{{make_ipv4(239, 1, 1, 0), 24, R1_ID, 0}};
    for (RouterNode& node : net.routers) node.router->set_rp_mappings(new_rp);
    net.pump(10000);

    CHECK(downstream_has(*net.routers[R1].router, JoinEntryKind::SharedStarG, shared_key, 2));
    CHECK(downstream_has(*net.routers[R1].router, JoinEntryKind::RptPruneSG, source_key, 2));
    CHECK(upstream_matches(*net.routers[R2].router, shared_key, 1,
                           make_ipv4(10, 1, 0, 1)));
    CHECK(upstream_matches(*net.routers[R2].router, source_key, 1,
                           make_ipv4(10, 1, 0, 1), true));

    net.clear_host_counts();
    for (int i = 0; i < kMeasuredPackets; ++i) {
        send_traffic_round(net, R1, 3000 + static_cast<uint64_t>(i), G, S, 1, S, 10000);
    }
    CHECK(net.hosts[H1].received_sequences.size() == static_cast<size_t>(kMeasuredPackets));
    CHECK(net.hosts[H2].received_sequences.size() == static_cast<size_t>(kMeasuredPackets));
    CHECK(net.hosts[H3].received_sequences.size() == static_cast<size_t>(kMeasuredPackets));
    h1_senders.clear();
    h2_senders.clear();
    h3_senders.clear();
    for (const HostDeliveryRecord& record : net.host_deliveries) {
        if (record.host == H1) h1_senders[record.sequence].insert(record.router);
        if (record.host == H2) h2_senders[record.sequence].insert(record.router);
        if (record.host == H3) h3_senders[record.sequence].insert(record.router);
    }
    for (const auto& entry : h1_senders) CHECK(entry.second == std::set<size_t>{R6});
    for (const auto& entry : h2_senders) CHECK(entry.second == std::set<size_t>{R5});
    for (const auto& entry : h3_senders) CHECK(entry.second == std::set<size_t>{R6});

    if (failures == 0) std::cout << "pim_topology_test: all topology checks passed\n";
    return failures == 0 ? 0 : 1;
}

}  // namespace

int main() {
    return run_topology_scenario();
}
