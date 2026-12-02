#include "pimsm/pim_sm.hpp"

#include <algorithm>
#include <deque>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace pimsm {

std::string ipv4_to_string(Ipv4 address) {
    std::ostringstream out;
    out << ((address >> 24) & 0xffu) << '.'
        << ((address >> 16) & 0xffu) << '.'
        << ((address >> 8) & 0xffu) << '.'
        << (address & 0xffu);
    return out.str();
}

bool parse_ipv4(const std::string& text, Ipv4& address) {
    unsigned int octets[4] = {0, 0, 0, 0};
    std::istringstream input(text);
    char dot = 0;
    for (int i = 0; i < 4; ++i) {
        input >> octets[i];
        if (octets[i] > 255) return false;
        if (i < 3) {
            input >> dot;
            if (dot != '.') return false;
        }
    }
    address = make_ipv4(static_cast<uint8_t>(octets[0]),
                        static_cast<uint8_t>(octets[1]),
                        static_cast<uint8_t>(octets[2]),
                        static_cast<uint8_t>(octets[3]));
    return true;
}

Ipv4 ipv4_prefix_mask(uint8_t prefix_length) {
    if (prefix_length == 0) return 0;
    if (prefix_length >= 32) return 0xffffffffu;
    return 0xffffffffu << (32 - prefix_length);
}

bool ipv4_matches_prefix(Ipv4 address, Ipv4 prefix, uint8_t prefix_length) {
    const Ipv4 mask = ipv4_prefix_mask(prefix_length);
    return (address & mask) == (prefix & mask);
}

std::string TreeKey::to_string() const {
    if (source == 0) return "(*," + ipv4_to_string(group) + ")";
    return "(" + ipv4_to_string(source) + "," + ipv4_to_string(group) + ")";
}

JoinEntryKind JoinPruneEntry::kind() const {
    if (wildcard_source && !rpt) return JoinEntryKind::SharedStarG;
    if (!wildcard_source && rpt) return JoinEntryKind::RptPruneSG;
    return JoinEntryKind::SourceSG;
}

JoinPruneEntry JoinPruneEntry::shared_join(Ipv4 group) {
    return JoinPruneEntry{group, 0, true, false};
}

JoinPruneEntry JoinPruneEntry::source_join(Ipv4 group, Ipv4 source) {
    return JoinPruneEntry{group, source, false, false};
}

JoinPruneEntry JoinPruneEntry::rpt_prune(Ipv4 group, Ipv4 source) {
    return JoinPruneEntry{group, source, false, true};
}

int compare_assert_metric(const AssertMetric& left, const AssertMetric& right) {
    if (left.rpt_bit != right.rpt_bit) return left.rpt_bit ? 1 : -1;
    if (left.preference != right.preference)
        return left.preference < right.preference ? -1 : 1;
    if (left.route_metric != right.route_metric)
        return left.route_metric < right.route_metric ? -1 : 1;
    if (left.ip_address != right.ip_address)
        return left.ip_address > right.ip_address ? -1 : 1;  // Highest IP wins.
    return 0;
}

bool assert_metric_better(const AssertMetric& candidate, const AssertMetric& current) {
    return compare_assert_metric(candidate, current) < 0;
}

void UnicastRoutingTable::add_route(const UnicastRoute& route) {
    routes_.push_back(route);
}

void UnicastRoutingTable::replace_routes(std::vector<UnicastRoute> routes) {
    routes_ = std::move(routes);
}

void UnicastRoutingTable::clear() {
    routes_.clear();
}

RpfResult UnicastRoutingTable::rpf(Ipv4 destination) const {
    RpfResult best;
    bool have = false;
    uint8_t best_prefix = -1;
    for (const UnicastRoute& route : routes_) {
        if (route.prefix_length > 32) continue;
        if (!ipv4_matches_prefix(destination, route.destination, route.prefix_length))
            continue;
        if (have) {
            if (route.prefix_length < best_prefix) continue;
            if (route.prefix_length == best_prefix) {
                if (route.preference > best.preference) continue;
                if (route.preference == best.preference && route.metric >= best.metric)
                    continue;
            }
        }
        have = true;
        best_prefix = route.prefix_length;
        best.valid = true;
        best.interface = route.interface;
        best.neighbor = route.next_hop == 0 ? destination : route.next_hop;
        best.connected = route.next_hop == 0;
        best.preference = route.preference;
        best.metric = route.metric;
        best.protocol = route.protocol;
    }
    return best;
}

const std::vector<UnicastRoute>& UnicastRoutingTable::routes() const noexcept {
    return routes_;
}

void RpMappingTable::replace_mappings(std::vector<RpMapping> mappings) {
    mappings_ = std::move(mappings);
}

Ipv4 RpMappingTable::select_rp(Ipv4 group) const {
    Ipv4 selected = 0;
    uint8_t best_prefix = -1;
    uint32_t best_priority = 0;
    for (const RpMapping& mapping : mappings_) {
        if (mapping.prefix_length > 32 || mapping.rp == 0) continue;
        if (!ipv4_matches_prefix(group, mapping.group_prefix, mapping.prefix_length))
            continue;
        if (selected == 0 || mapping.prefix_length > best_prefix ||
            (mapping.prefix_length == best_prefix && mapping.priority < best_priority)) {
            selected = mapping.rp;
            best_prefix = mapping.prefix_length;
            best_priority = mapping.priority;
        }
    }
    return selected;
}

const std::vector<RpMapping>& RpMappingTable::mappings() const noexcept {
    return mappings_;
}

namespace {

struct DownstreamState {
    InterfaceId interface = 0;
    TimeMs expires_at = 0;
    TimeMs last_seen = 0;
    bool persistent = false;
};

struct UpstreamState {
    TreeKey key;
    bool shared_tree = false;
    bool rpt_tree = false;
    bool source_root = false;
    Ipv4 root = 0;
    bool root_local = false;
    RpfResult rpf;
    bool desired = false;
    bool sent = false;
    TimeMs last_send = 0;
    bool switch_initiated = false;
    bool source_ready = false;
    bool source_active = false;
    bool rpt_desired = false;
    bool rpt_sent = false;
    Ipv4 register_originator = 0;
    bool registration_active = true;
    bool register_stop_sent = false;
};

struct AssertState {
    AssertPhase phase = AssertPhase::NoInfo;
    Ipv4 winner = 0;
    AssertMetric winner_metric;
    AssertMetric local_metric;
    bool has_local_metric = false;
    TimeMs expires_at = 0;
    TimeMs last_send = 0;
};

struct AssertKey {
    TreeKey tree;
    InterfaceId interface = 0;

    bool operator<(const AssertKey& other) const {
        if (tree < other.tree) return true;
        if (other.tree < tree) return false;
        return interface < other.interface;
    }
};

struct NeighborState {
    TimeMs expires_at = 0;
};

bool downstream_active(const DownstreamState& state, TimeMs now) {
    return state.persistent || state.expires_at > now;
}

}  // namespace

struct PimRouter::Impl {
    RouterConfig config;
    std::map<InterfaceId, InterfaceConfig> interfaces;
    UnicastRoutingTable routes;
    RpMappingTable rp_mappings;
    std::deque<ControlAction> outbox;
    RouterStats stats;
    TimeMs now = 0;

    std::map<TreeKey, std::map<InterfaceId, DownstreamState>> shared_downstream;
    std::map<TreeKey, std::map<InterfaceId, DownstreamState>> source_downstream;
    std::map<TreeKey, std::map<InterfaceId, DownstreamState>> rpt_downstream;

    std::map<TreeKey, UpstreamState> shared_upstream;
    std::map<TreeKey, UpstreamState> source_upstream;
    std::map<TreeKey, UpstreamState> rpt_upstream;

    std::map<AssertKey, AssertState> assert_states;
    std::map<std::pair<InterfaceId, Ipv4>, NeighborState> neighbors;

    explicit Impl(RouterConfig router_config)
        : config(std::move(router_config)), now(config.start_time) {}

    const InterfaceConfig* interface_config(InterfaceId id) const {
        auto it = interfaces.find(id);
        return it == interfaces.end() ? nullptr : &it->second;
    }

    bool interface_available(InterfaceId id, bool require_pim = false) const {
        const InterfaceConfig* interface = interface_config(id);
        if (interface == nullptr || !interface->enabled) return false;
        if (require_pim && !interface->pim_enabled) return false;
        return interface->multicast_enabled;
    }

    bool is_local_address(Ipv4 address) const {
        if (address == 0) return false;
        if (config.primary_address != 0 && address == config.primary_address)
            return true;
        for (const auto& entry : interfaces) {
            if (entry.second.address == address) return true;
        }
        return false;
    }

    RpfResult local_rpf(Ipv4 root) const {
        RpfResult result;
        result.valid = true;
        result.neighbor = root;
        result.connected = true;
        result.protocol = "local";
        for (const auto& entry : interfaces) {
            if (entry.second.address == root) {
                result.interface = entry.first;
                return result;
            }
        }
        if (config.primary_address == root) {
            for (const auto& entry : interfaces) {
                if (entry.second.name == "lo0" || entry.second.prefix_length == 32) {
                    result.interface = entry.first;
                    return result;
                }
            }
        }
        result.interface = 0;
        return result;
    }

    RpfResult rpf_to(Ipv4 root) const {
        if (is_local_address(root)) return local_rpf(root);
        RpfResult result = routes.rpf(root);
        if (result.valid && !interface_available(result.interface, false))
            result.valid = false;
        return result;
    }

    bool rpf_matches_packet(const DataPacket& packet, const RpfResult& rpf) const {
        if (!rpf.valid || packet.ingress_interface != rpf.interface)
            return false;
        return rpf.neighbor == 0 || packet.ingress_neighbor == 0 ||
               packet.ingress_neighbor == rpf.neighbor;
    }

    AssertMetric local_assert_metric(AssertContext context, Ipv4 group,
                                     Ipv4 source, InterfaceId interface) const {
        AssertMetric metric;
        metric.rpt_bit = context == AssertContext::SharedTree;
        Ipv4 root = context == AssertContext::SharedTree
                        ? rp_mappings.select_rp(group)
                        : source;
        RpfResult rpf = rpf_to(root);
        if (rpf.valid) {
            metric.preference = rpf.preference;
            metric.route_metric = rpf.metric;
        }
        const InterfaceConfig* iface = interface_config(interface);
        metric.ip_address = config.primary_address != 0
                               ? config.primary_address
                               : (iface == nullptr ? 0 : iface->address);
        return metric;
    }

    void emit(ControlAction action) { outbox.push_back(std::move(action)); }

    void send_join_prune(InterfaceId egress, Ipv4 upstream_neighbor, TimeMs now_value,
                        std::vector<JoinPruneEntry> joins,
                        std::vector<JoinPruneEntry> prunes,
                        const std::string& detail) {
        const InterfaceConfig* iface = interface_config(egress);
        if (iface == nullptr || !iface->enabled) return;

        PimMessage message;
        message.type = PimMessage::Type::JoinPrune;
        message.source_address = iface->address;
        message.join_prune.upstream_neighbor = upstream_neighbor;
        message.join_prune.hold_ms = config.timers.join_hold_ms;
        message.join_prune.joins = std::move(joins);
        message.join_prune.prunes = std::move(prunes);

        ControlAction action;
        action.kind = ControlAction::Kind::PimMessage;
        action.pim = std::move(message);
        action.egress_interface = egress;
        action.destination = kAllPimRouters;
        action.detail = detail;
        emit(std::move(action));
        (void)now_value;
    }

    void emit_assert(AssertContext context, const TreeKey& key, InterfaceId interface,
                     TimeMs now_value, const AssertMetric& metric,
                     Ipv4 message_source = 0) {
        const InterfaceConfig* iface = interface_config(interface);
        if (iface == nullptr || !iface->enabled) return;

        AssertMessage assert_message;
        assert_message.group = key.group;
        assert_message.source = context == AssertContext::SourceTree ? key.source : message_source;
        assert_message.sender_address = iface->address;
        assert_message.rpt_bit = context == AssertContext::SharedTree;
        assert_message.metric_preference = metric.preference;
        assert_message.route_metric = metric.route_metric;
        assert_message.assert_address = metric.ip_address != 0 ? metric.ip_address
                                                               : config.primary_address;

        PimMessage message;
        message.type = PimMessage::Type::Assert;
        message.source_address = iface->address;
        message.assert_message = assert_message;

        ControlAction action;
        action.kind = ControlAction::Kind::PimMessage;
        action.pim = std::move(message);
        action.egress_interface = interface;
        action.destination = kAllPimRouters;
        action.detail = context == AssertContext::SharedTree ? "Assert(*,G)" : "Assert(S,G)";
        emit(std::move(action));

        AssertKey assert_key{key, interface};
        AssertState& state = assert_states[assert_key];
        state.local_metric = metric;
        state.has_local_metric = true;
        state.last_send = now_value;
        stats.asserts_sent++;
    }

    void touch_downstream(
        std::map<TreeKey, std::map<InterfaceId, DownstreamState>>& table,
        const TreeKey& key, InterfaceId interface, TimeMs now_value, TimeMs hold_ms) {
        auto& inner = table[key];
        auto existing = inner.find(interface);
        bool persistent = existing != inner.end() && existing->second.persistent;
        DownstreamState& state = inner[interface];
        state.interface = interface;
        state.last_seen = now_value;
        state.persistent = persistent;
        state.expires_at = persistent ? kForever : now_value + std::max<TimeMs>(1, hold_ms);
    }

    void add_local_downstream(
        std::map<TreeKey, std::map<InterfaceId, DownstreamState>>& table,
        const TreeKey& key, InterfaceId interface) {
        DownstreamState& state = table[key][interface];
        state.interface = interface;
        state.last_seen = now;
        state.persistent = true;
        state.expires_at = kForever;
    }

    bool assert_is_loser(AssertContext context, const TreeKey& key,
                         InterfaceId interface, TimeMs now_value) const {
        (void)context;
        AssertKey assert_key{key, interface};
        auto it = assert_states.find(assert_key);
        if (it == assert_states.end()) return false;
        return it->second.phase == AssertPhase::Lost && it->second.expires_at > now_value;
    }

    std::vector<InterfaceId> shared_oil(Ipv4 group, Ipv4 source, TimeMs now_value) const {
        std::set<InterfaceId> oil;
        TreeKey shared_key{group, 0};
        TreeKey source_key{group, source};

        auto shared_it = shared_downstream.find(shared_key);
        if (shared_it != shared_downstream.end()) {
            for (const auto& entry : shared_it->second) {
                const DownstreamState& state = entry.second;
                if (!downstream_active(state, now_value) ||
                    !interface_available(state.interface, true))
                    continue;
                auto rpt_it = rpt_downstream.find(source_key);
                if (rpt_it != rpt_downstream.end()) {
                    auto pruned = rpt_it->second.find(state.interface);
                    if (pruned != rpt_it->second.end() &&
                        downstream_active(pruned->second, now_value))
                        continue;
                }
                if (assert_is_loser(AssertContext::SharedTree, shared_key,
                                    state.interface, now_value))
                    continue;
                oil.insert(state.interface);
            }
        }

        auto source_it = source_downstream.find(source_key);
        if (source_it != source_downstream.end()) {
            for (const auto& entry : source_it->second) {
                if (downstream_active(entry.second, now_value) &&
                    interface_available(entry.first, true) &&
                    !assert_is_loser(AssertContext::SharedTree, shared_key,
                                      entry.first, now_value))
                    oil.insert(entry.first);
            }
        }
        return std::vector<InterfaceId>(oil.begin(), oil.end());
    }

    std::vector<InterfaceId> source_oil(Ipv4 group, Ipv4 source, TimeMs now_value) const {
        std::set<InterfaceId> oil;
        TreeKey source_key{group, source};
        TreeKey shared_key{group, 0};

        auto source_it = source_downstream.find(source_key);
        if (source_it != source_downstream.end()) {
            for (const auto& entry : source_it->second) {
                if (downstream_active(entry.second, now_value) &&
                    interface_available(entry.first, true) &&
                    !assert_is_loser(AssertContext::SourceTree, source_key,
                                      entry.first, now_value))
                    oil.insert(entry.first);
            }
        }

        auto shared_it = shared_downstream.find(shared_key);
        if (shared_it != shared_downstream.end()) {
            for (const auto& entry : shared_it->second) {
                if (!downstream_active(entry.second, now_value) ||
                    !interface_available(entry.first, true))
                    continue;
                auto rpt_it = rpt_downstream.find(source_key);
                bool explicitly_source_joined = false;
                if (source_it != source_downstream.end())
                    explicitly_source_joined = source_it->second.count(entry.first) != 0;
                if (!explicitly_source_joined) {
                    bool pruned = false;
                    if (rpt_it != rpt_downstream.end()) {
                        auto prune_entry = rpt_it->second.find(entry.first);
                        pruned = prune_entry != rpt_it->second.end() &&
                                 downstream_active(prune_entry->second, now_value);
                    }
                    if (pruned)
                        continue;
                }
                if (assert_is_loser(AssertContext::SourceTree, source_key,
                                    entry.first, now_value))
                    continue;
                oil.insert(entry.first);
            }
        }
        return std::vector<InterfaceId>(oil.begin(), oil.end());
    }

    void expire(TimeMs now_value) {
        now = now_value;
        auto expire_table = [&](auto& table) {
            for (auto& key_map : table) {
                for (auto it = key_map.second.begin(); it != key_map.second.end();) {
                    if (!it->second.persistent && it->second.expires_at <= now_value)
                        it = key_map.second.erase(it);
                    else
                        ++it;
                }
            }
        };
        expire_table(shared_downstream);
        expire_table(source_downstream);
        expire_table(rpt_downstream);

        for (auto it = assert_states.begin(); it != assert_states.end();) {
            if (it->second.expires_at <= now_value)
                it = assert_states.erase(it);
            else
                ++it;
        }
        for (auto it = neighbors.begin(); it != neighbors.end();) {
            if (it->second.expires_at <= now_value)
                it = neighbors.erase(it);
            else
                ++it;
        }
    }

    void reconcile_shared(Ipv4 group, TimeMs now_value) {
        TreeKey key{group, 0};
        bool has_downstream = false;
        auto down_it = shared_downstream.find(key);
        if (down_it != shared_downstream.end()) {
            for (const auto& entry : down_it->second) {
                if (downstream_active(entry.second, now_value) &&
                    interface_available(entry.first, true)) {
                    has_downstream = true;
                    break;
                }
            }
        }

        Ipv4 rp = rp_mappings.select_rp(group);
        UpstreamState& upstream = shared_upstream[key];
        upstream.key = key;
        upstream.shared_tree = true;

        if (rp == 0) {
            upstream.desired = false;
            return;
        }

        bool root_local = is_local_address(rp);
        RpfResult rpf = root_local ? local_rpf(rp) : rpf_to(rp);
        bool path_ok = root_local || (rpf.valid && interface_available(rpf.interface, true));

        if (has_downstream && path_ok) {
            bool path_changed =
                upstream.sent &&
                (upstream.root_local != root_local ||
                 (!upstream.root_local &&
                  (upstream.rpf.interface != rpf.interface ||
                   upstream.rpf.neighbor != rpf.neighbor)));
            if (path_changed) {
                if (!upstream.root_local) {
                send_join_prune(upstream.rpf.interface, upstream.rpf.neighbor, now_value,
                                {}, {JoinPruneEntry::shared_join(group)},
                                "Prune(*,G) after RPF change");
                }
                upstream.sent = false;
            }

            upstream.root = rp;
            upstream.root_local = root_local;
            upstream.rpf = rpf;
            upstream.desired = true;
            bool refresh = upstream.sent &&
                           now_value - upstream.last_send >= config.timers.join_refresh_ms;
            if (!upstream.sent || refresh) {
                if (!root_local) {
                    send_join_prune(rpf.interface, rpf.neighbor, now_value,
                                    {JoinPruneEntry::shared_join(group)}, {},
                                    "Join(*,G) toward RP");
                }
                upstream.sent = true;
                upstream.last_send = now_value;
            }
        } else if (upstream.sent && !upstream.root_local) {
            send_join_prune(upstream.rpf.interface, upstream.rpf.neighbor, now_value,
                            {}, {JoinPruneEntry::shared_join(group)},
                            "Prune(*,G) with empty OIL");
            upstream.sent = false;
            upstream.desired = false;
        }
    }

    void reconcile_source(Ipv4 group, Ipv4 source, TimeMs now_value) {
        TreeKey key{group, source};
        UpstreamState& upstream = source_upstream[key];
        upstream.key = key;

        bool has_explicit_downstream = false;
        auto down_it = source_downstream.find(key);
        if (down_it != source_downstream.end()) {
            for (const auto& entry : down_it->second) {
                if (downstream_active(entry.second, now_value) &&
                    interface_available(entry.first, true)) {
                    has_explicit_downstream = true;
                    break;
                }
            }
        }

        bool desired = has_explicit_downstream || upstream.switch_initiated;
        RpfResult rpf = rpf_to(source);
        bool path_ok = rpf.valid && interface_available(rpf.interface, true);

        if (desired && path_ok) {
            if (upstream.sent && !upstream.source_root &&
                (upstream.rpf.interface != rpf.interface ||
                 upstream.rpf.neighbor != rpf.neighbor)) {
                send_join_prune(upstream.rpf.interface, upstream.rpf.neighbor, now_value,
                                {}, {JoinPruneEntry::source_join(group, source)},
                                "Prune(S,G) after RPF change");
                upstream.sent = false;
            }

            upstream.root = source;
            upstream.rpf = rpf;
            upstream.desired = true;
            upstream.source_root = rpf.connected;

            bool refresh = upstream.sent &&
                           now_value - upstream.last_send >= config.timers.join_refresh_ms;
            if (!upstream.sent || refresh) {
                if (!rpf.connected) {
                    send_join_prune(rpf.interface, rpf.neighbor, now_value,
                                    {JoinPruneEntry::source_join(group, source)}, {},
                                    "Join(S,G) toward source");
                }
                upstream.sent = true;
                upstream.last_send = now_value;
            }
        } else if (upstream.sent && !upstream.source_root) {
            send_join_prune(upstream.rpf.interface, upstream.rpf.neighbor, now_value,
                            {}, {JoinPruneEntry::source_join(group, source)},
                            "Prune(S,G) with empty OIL");
            upstream.sent = false;
            upstream.desired = false;
        }

        auto shared_it = shared_downstream.find(TreeKey{group, 0});
        bool has_shared_demand = false;
        if (shared_it != shared_downstream.end()) {
            for (const auto& entry : shared_it->second) {
                if (downstream_active(entry.second, now_value) &&
                    interface_available(entry.first, true)) {
                    has_shared_demand = true;
                    break;
                }
            }
        }
        upstream.rpt_desired = upstream.source_active && has_shared_demand;
        reconcile_rpt_prune(group, source, now_value);
    }

    void reconcile_rpt_prune(Ipv4 group, Ipv4 source, TimeMs now_value) {
        TreeKey key{group, source};
        UpstreamState& upstream = rpt_upstream[key];
        upstream.key = key;
        upstream.rpt_tree = true;

        Ipv4 rp = rp_mappings.select_rp(group);
        bool received_prune = false;
        auto rpt_it = rpt_downstream.find(key);
        if (rpt_it != rpt_downstream.end()) {
            for (const auto& entry : rpt_it->second) {
                if (downstream_active(entry.second, now_value)) {
                    received_prune = true;
                    break;
                }
            }
        }

        bool shared_rpt_oil_empty = true;
        auto shared_it = shared_downstream.find(TreeKey{group, 0});
        if (shared_it != shared_downstream.end()) {
            for (const auto& entry : shared_it->second) {
                if (!downstream_active(entry.second, now_value) ||
                    !interface_available(entry.first, true))
                    continue;
                bool pruned = false;
                if (rpt_it != rpt_downstream.end()) {
                    auto prune_entry = rpt_it->second.find(entry.first);
                    pruned = prune_entry != rpt_it->second.end() &&
                             downstream_active(prune_entry->second, now_value);
                }
                bool assert_blocked = assert_is_loser(
                    AssertContext::SharedTree, TreeKey{group, 0}, entry.first, now_value);
                if (!pruned && !assert_blocked) {
                    shared_rpt_oil_empty = false;
                    break;
                }
            }
        }

        auto source_it = source_upstream.find(key);
        bool local_switch_prune = source_it != source_upstream.end() &&
                                  source_it->second.rpt_desired;
        bool desired = local_switch_prune || (received_prune && shared_rpt_oil_empty);
        upstream.desired = desired;

        if (rp == 0 || !desired) {
            if (upstream.sent && rp != 0) {
                send_join_prune(upstream.rpf.interface, upstream.rpf.neighbor, now_value,
                                {JoinPruneEntry::rpt_prune(group, source)}, {},
                                "Join(S,G,rpt) cancelling prune");
            }
            upstream.sent = false;
            return;
        }

        bool root_local = is_local_address(rp);
        RpfResult rpf = root_local ? local_rpf(rp) : rpf_to(rp);
        bool path_ok = root_local || (rpf.valid && interface_available(rpf.interface, true));
        if (!path_ok) return;

        bool rpt_path_changed =
            upstream.sent &&
            (upstream.root_local != root_local ||
             (!upstream.root_local &&
              (upstream.rpf.interface != rpf.interface ||
               upstream.rpf.neighbor != rpf.neighbor)));
        if (rpt_path_changed) {
            if (!upstream.root_local) {
            send_join_prune(upstream.rpf.interface, upstream.rpf.neighbor, now_value,
                            {}, {JoinPruneEntry::rpt_prune(group, source)},
                            "Refresh (S,G,rpt) on new RPF");
            }
            upstream.sent = false;
        }

        upstream.root = rp;
        upstream.root_local = root_local;
        upstream.rpf = rpf;

        bool refresh = upstream.sent &&
                       now_value - upstream.last_send >= config.timers.join_refresh_ms;
        if (!upstream.sent || refresh) {
            if (!root_local) {
                send_join_prune(rpf.interface, rpf.neighbor, now_value, {},
                                {JoinPruneEntry::rpt_prune(group, source)},
                                "Prune(S,G,rpt) toward RP");
            }
            upstream.sent = true;
            upstream.rpt_sent = true;
            upstream.last_send = now_value;
        }
    }

    void reconcile_all(TimeMs now_value) {
        std::set<Ipv4> groups;
        auto collect_groups = [&](const auto& table) {
            for (const auto& entry : table) groups.insert(entry.first.group);
        };
        collect_groups(shared_downstream);
        collect_groups(source_downstream);
        collect_groups(rpt_downstream);
        collect_groups(shared_upstream);
        collect_groups(source_upstream);
        collect_groups(rpt_upstream);

        for (Ipv4 group : groups) reconcile_shared(group, now_value);

        std::set<TreeKey> source_keys;
        auto collect_keys = [&](const auto& table) {
            for (const auto& entry : table)
                if (entry.first.source != 0) source_keys.insert(entry.first);
        };
        collect_keys(source_downstream);
        collect_keys(rpt_downstream);
        collect_keys(source_upstream);
        collect_keys(rpt_upstream);
        for (const TreeKey& key : source_keys)
            reconcile_source(key.group, key.source, now_value);
    }

    void handle_assert(const PimMessage& message, TimeMs now_value) {
        const AssertMessage& incoming = message.assert_message;
        AssertContext context = incoming.rpt_bit ? AssertContext::SharedTree
                                                : AssertContext::SourceTree;
        TreeKey key = context == AssertContext::SharedTree
                          ? TreeKey{incoming.group, 0}
                          : TreeKey{incoming.group, incoming.source};
        InterfaceId interface = message.ingress_interface;
        AssertKey assert_key{key, interface};
        AssertState& state = assert_states[assert_key];

        AssertMetric received;
        received.rpt_bit = incoming.rpt_bit;
        received.preference = incoming.metric_preference;
        received.route_metric = incoming.route_metric;
        received.ip_address = incoming.assert_address != 0
                                  ? incoming.assert_address
                                  : (incoming.sender_address != 0 ? incoming.sender_address
                                                                  : message.source_address);

        if (!state.has_local_metric) {
            state.local_metric =
                local_assert_metric(context, incoming.group, incoming.source, interface);
            state.has_local_metric = true;
        }

        int comparison = compare_assert_metric(received, state.local_metric);
        state.expires_at = now_value + config.timers.assert_hold_ms;

        if (comparison < 0) {
            state.phase = AssertPhase::Lost;
            state.winner = received.ip_address;
            state.winner_metric = received;
        } else {
            bool was_winner = state.phase == AssertPhase::Won;
            state.phase = AssertPhase::Won;
            state.winner = config.primary_address != 0
                               ? config.primary_address
                               : (interface_config(interface) == nullptr
                                      ? 0
                                      : interface_config(interface)->address);
            state.winner_metric = state.local_metric;
            if (comparison > 0 || !was_winner)
                emit_assert(context, key, interface, now_value, state.local_metric,
                            incoming.source);
        }
    }

    void handle_join_prune(const PimMessage& message, TimeMs now_value) {
        const JoinPruneMessage& jp = message.join_prune;
        if (jp.upstream_neighbor != 0 && !is_local_address(jp.upstream_neighbor)) {
            stats.ignored_misaddressed++;
            return;
        }

        neighbors[{message.ingress_interface, message.source_address}] =
            NeighborState{now_value + config.timers.neighbor_hold_ms};

        auto apply_entry = [&](const JoinPruneEntry& entry, bool in_prune_list) {
            const InterfaceId ingress = message.ingress_interface;
            if (entry.kind() == JoinEntryKind::SharedStarG) {
                TreeKey key{entry.group, 0};
                if (in_prune_list)
                    shared_downstream[key].erase(ingress);
                else
                    touch_downstream(shared_downstream, key, ingress, now_value, jp.hold_ms);
            } else if (entry.kind() == JoinEntryKind::SourceSG) {
                TreeKey key{entry.group, entry.source};
                if (in_prune_list)
                    source_downstream[key].erase(ingress);
                else
                    touch_downstream(source_downstream, key, ingress, now_value, jp.hold_ms);
            } else {
                TreeKey key{entry.group, entry.source};
                if (in_prune_list)
                    touch_downstream(rpt_downstream, key, ingress, now_value, jp.hold_ms);
                else
                    rpt_downstream[key].erase(ingress);
            }
        };

        for (const JoinPruneEntry& entry : jp.joins) apply_entry(entry, false);
        for (const JoinPruneEntry& entry : jp.prunes) apply_entry(entry, true);
        reconcile_all(now_value);
    }

    void receive_pim(const PimMessage& message, TimeMs now_value) {
        expire(now_value);
        stats.pim_messages_received++;
        if (message.type == PimMessage::Type::JoinPrune) {
            stats.join_prune_messages++;
            handle_join_prune(message, now_value);
        } else if (message.type == PimMessage::Type::Assert) {
            stats.assert_messages_received++;
            handle_assert(message, now_value);
        } else if (message.type == PimMessage::Type::Hello) {
            neighbors[{message.ingress_interface, message.source_address}] =
                NeighborState{now_value + message.hello.hold_ms};
        }
    }

    void maybe_trigger_assert(const DataPacket& packet, TimeMs now_value) {
        const Ipv4 group = packet.group;
        const Ipv4 source = packet.source;
        const InterfaceId ingress = packet.ingress_interface;
        TreeKey source_key{group, source};

        auto source_it = source_upstream.find(source_key);
        if (source_it != source_upstream.end() && source_it->second.source_active) {
            std::vector<InterfaceId> oil = source_oil(group, source, now_value);
            if (std::find(oil.begin(), oil.end(), ingress) != oil.end()) {
                AssertMetric metric =
                    local_assert_metric(AssertContext::SourceTree, group, source, ingress);
                emit_assert(AssertContext::SourceTree, source_key, ingress, now_value, metric);
                return;
            }
        }

        std::vector<InterfaceId> oil = shared_oil(group, source, now_value);
        if (std::find(oil.begin(), oil.end(), ingress) != oil.end()) {
            AssertMetric metric =
                local_assert_metric(AssertContext::SharedTree, group, source, ingress);
            emit_assert(AssertContext::SharedTree, TreeKey{group, 0}, ingress, now_value,
                        metric, source);
        }
    }

    void emit_register(const DataPacket& packet, Ipv4 rp, Ipv4 originator,
                       InterfaceId egress, TimeMs now_value) {
        RegisterMessage registration;
        registration.rp = rp;
        registration.originator = originator;
        registration.packet = packet;
        registration.stop = false;

        ControlAction action;
        action.kind = ControlAction::Kind::Register;
        action.register_message = registration;
        action.egress_interface = egress;
        action.destination = rp;
        action.detail = "PIM Register";
        emit(std::move(action));
        stats.registers_sent++;
        (void)now_value;
    }

    void maybe_send_register_stop(Ipv4 group, Ipv4 source, TimeMs now_value) {
        TreeKey key{group, source};
        auto it = source_upstream.find(key);
        if (it == source_upstream.end() || it->second.register_originator == 0 ||
            it->second.register_stop_sent)
            return;

        RegisterMessage stop;
        stop.rp = config.primary_address;
        stop.originator = it->second.register_originator;
        stop.stop = true;
        stop.packet.group = group;
        stop.packet.source = source;

        ControlAction action;
        action.kind = ControlAction::Kind::RegisterStop;
        action.register_message = stop;
        action.egress_interface = it->second.rpf.interface;
        action.destination = stop.originator;
        action.detail = "PIM Register-Stop";
        emit(std::move(action));
        it->second.register_stop_sent = true;
        (void)now_value;
    }

    DataForwardResult receive_data(const DataPacket& packet, TimeMs now_value) {
        expire(now_value);
        stats.data_packets_received++;
        DataForwardResult result;
        result.received = true;

        const InterfaceConfig* ingress = interface_config(packet.ingress_interface);
        if (ingress == nullptr || !ingress->enabled || !ingress->multicast_enabled) {
            stats.rpf_failures++;
            result.reason = "unknown or disabled ingress interface";
            return result;
        }

        const Ipv4 group = packet.group;
        const Ipv4 source = packet.source;
        const TreeKey source_key{group, source};
        const TreeKey shared_key{group, 0};

        RpfResult source_rpf = rpf_to(source);
        bool source_path_valid = rpf_matches_packet(packet, source_rpf);
        Ipv4 rp = rp_mappings.select_rp(group);
        RpfResult shared_rpf = rp != 0 ? rpf_to(rp) : RpfResult{};
        bool shared_path_valid = rp != 0 && rpf_matches_packet(packet, shared_rpf);

        auto source_it = source_upstream.find(source_key);
        UpstreamState* source_up = source_it == source_upstream.end() ? nullptr : &source_it->second;
        auto shared_it = shared_upstream.find(shared_key);
        bool has_shared_state = shared_it != shared_upstream.end();

        if (source_up != nullptr && source_up->source_active) {
            result.rpf_valid = source_path_valid;
            if (!source_path_valid) {
                stats.rpf_failures++;
                maybe_trigger_assert(packet, now_value);
                result.reason = "strict (S,G) RPF check failed";
                return result;
            }
            source_up->source_ready = true;
            reconcile_source(group, source, now_value);
            std::vector<InterfaceId> oil = source_oil(group, source, now_value);
            oil.erase(std::remove(oil.begin(), oil.end(), packet.ingress_interface), oil.end());
            result.accepted = true;
            result.used_source_tree = true;
            result.egress_interfaces = oil;
            result.reason = "forwarded on active (S,G) tree";
            stats.data_accepted++;
            return result;
        }

        if (source_path_valid && (source_up != nullptr || has_shared_state ||
                                  source_rpf.connected)) {
            UpstreamState& source_state = source_upstream[source_key];
            source_state.key = source_key;
            source_state.switch_initiated = true;
            source_state.source_ready = true;
            source_state.source_active = true;
            source_state.source_root = source_rpf.connected;
            reconcile_source(group, source, now_value);
            maybe_send_register_stop(group, source, now_value);

            if (source_rpf.connected && rp != 0 && !is_local_address(rp) &&
                source_state.registration_active) {
                Ipv4 originator = config.primary_address != 0
                                      ? config.primary_address
                                      : ingress->address;
                RpfResult rp_rpf = rpf_to(rp);
                emit_register(packet, rp, originator, rp_rpf.interface, now_value);
                result.register_emitted = true;
            }

            std::vector<InterfaceId> oil = source_oil(group, source, now_value);
            oil.erase(std::remove(oil.begin(), oil.end(), packet.ingress_interface), oil.end());
            result.rpf_valid = true;
            result.accepted = true;
            result.used_source_tree = true;
            result.egress_interfaces = oil;
            result.reason = "SPT RPF validated; switch committed";
            stats.data_accepted++;
            return result;
        }

        if (shared_path_valid) {
            UpstreamState& source_state = source_upstream[source_key];
            source_state.key = source_key;
            source_state.switch_initiated = true;
            if (source_state.register_originator == 0)
                source_state.registration_active = true;
            reconcile_source(group, source, now_value);

            std::vector<InterfaceId> oil = shared_oil(group, source, now_value);
            oil.erase(std::remove(oil.begin(), oil.end(), packet.ingress_interface), oil.end());
            result.rpf_valid = true;
            result.accepted = true;
            result.used_shared_tree = true;
            result.egress_interfaces = oil;
            result.reason = "forwarded on (*,G) while building SPT";
            stats.data_accepted++;
            return result;
        }

        stats.rpf_failures++;
        maybe_trigger_assert(packet, now_value);
        result.reason = "strict RPF check failed for both trees";
        return result;
    }

    DataForwardResult receive_register(const RegisterMessage& message, TimeMs now_value) {
        expire(now_value);
        stats.registers_received++;
        DataForwardResult result;
        result.received = true;

        const DataPacket& packet = message.packet;
        const Ipv4 group = packet.group;
        const Ipv4 source = packet.source;
        TreeKey source_key{group, source};

        if (message.rp != 0 && !is_local_address(message.rp)) {
            result.reason = "Register addressed to another RP";
            return result;
        }

        UpstreamState& source_state = source_upstream[source_key];
        source_state.key = source_key;
        source_state.switch_initiated = true;
        source_state.register_originator = message.originator;
        source_state.registration_active = true;
        reconcile_source(group, source, now_value);

        std::vector<InterfaceId> oil = shared_oil(group, source, now_value);
        result.rpf_valid = true;
        result.accepted = true;
        result.used_shared_tree = true;
        result.egress_interfaces = oil;
        result.reason = "decapsulated Register on RP shared tree";
        stats.data_accepted++;
        return result;
    }

    void receive_register_stop(const RegisterMessage& message, TimeMs now_value) {
        expire(now_value);
        stats.register_stops_received++;
        TreeKey key{message.packet.group, message.packet.source};
        auto it = source_upstream.find(key);
        if (it != source_upstream.end())
            it->second.registration_active = false;
    }

    void request_assert(AssertContext context, Ipv4 group, Ipv4 source,
                        InterfaceId interface, TimeMs now_value) {
        expire(now_value);
        if (interface_config(interface) == nullptr) return;
        TreeKey key = context == AssertContext::SharedTree ? TreeKey{group, 0}
                                                           : TreeKey{group, source};
        AssertMetric metric = local_assert_metric(context, group, source, interface);
        emit_assert(context, key, interface, now_value, metric, source);
    }

    void tick(TimeMs now_value) {
        expire(now_value);
        reconcile_all(now_value);

        for (auto& entry : assert_states) {
            const AssertKey& key = entry.first;
            AssertState& state = entry.second;
            if (state.phase != AssertPhase::Won) continue;
            if (now_value - state.last_send < config.timers.assert_refresh_ms) continue;
            AssertContext context = key.tree.source == 0 ? AssertContext::SharedTree
                                                         : AssertContext::SourceTree;
            emit_assert(context, key.tree, key.interface, now_value, state.local_metric,
                       key.tree.source);
        }
    }

    std::vector<ControlAction> drain_actions() {
        std::vector<ControlAction> actions;
        actions.reserve(outbox.size());
        while (!outbox.empty()) {
            actions.push_back(std::move(outbox.front()));
            outbox.pop_front();
        }
        return actions;
    }
};

PimRouter::PimRouter(RouterConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

PimRouter::~PimRouter() = default;
PimRouter::PimRouter(PimRouter&&) noexcept = default;
PimRouter& PimRouter::operator=(PimRouter&&) noexcept = default;

const RouterConfig& PimRouter::config() const noexcept { return impl_->config; }

bool PimRouter::has_address(Ipv4 address) const { return impl_->is_local_address(address); }

const InterfaceConfig* PimRouter::interface_config(InterfaceId id) const {
    return impl_->interface_config(id);
}

void PimRouter::add_interface(const InterfaceConfig& interface) {
    impl_->interfaces[interface.id] = interface;
}

bool PimRouter::set_interface_enabled(InterfaceId id, bool enabled) {
    auto it = impl_->interfaces.find(id);
    if (it == impl_->interfaces.end()) return false;
    it->second.enabled = enabled;
    return true;
}

void PimRouter::replace_routes(std::vector<UnicastRoute> routes) {
    impl_->routes.replace_routes(std::move(routes));
    impl_->reconcile_all(impl_->now);
}

void PimRouter::set_rp_mappings(std::vector<RpMapping> mappings) {
    impl_->rp_mappings.replace_mappings(std::move(mappings));
    impl_->reconcile_all(impl_->now);
}

void PimRouter::add_local_receiver(InterfaceId interface, Ipv4 group, Ipv4 source) {
    if (source == 0)
        impl_->add_local_downstream(impl_->shared_downstream, TreeKey{group, 0}, interface);
    else
        impl_->add_local_downstream(impl_->source_downstream, TreeKey{group, source},
                                     interface);
    impl_->reconcile_all(impl_->now);
}

void PimRouter::remove_local_receiver(InterfaceId interface, Ipv4 group, Ipv4 source) {
    if (source == 0)
        impl_->shared_downstream[TreeKey{group, 0}].erase(interface);
    else
        impl_->source_downstream[TreeKey{group, source}].erase(interface);
    impl_->reconcile_all(impl_->now);
}

void PimRouter::receive_pim(const PimMessage& message, TimeMs now) {
    impl_->receive_pim(message, now);
}

DataForwardResult PimRouter::receive_data(const DataPacket& packet, TimeMs now) {
    return impl_->receive_data(packet, now);
}

DataForwardResult PimRouter::receive_register(const RegisterMessage& message, TimeMs now) {
    return impl_->receive_register(message, now);
}

void PimRouter::receive_register_stop(const RegisterMessage& message, TimeMs now) {
    impl_->receive_register_stop(message, now);
}

void PimRouter::request_assert(AssertContext context, Ipv4 group, Ipv4 source,
                                InterfaceId interface, TimeMs now) {
    impl_->request_assert(context, group, source, interface, now);
}

void PimRouter::tick(TimeMs now) { impl_->tick(now); }

std::vector<ControlAction> PimRouter::drain_actions() { return impl_->drain_actions(); }

std::vector<DownstreamView> PimRouter::downstream_states() const {
    std::vector<DownstreamView> views;
    auto append = [&](const auto& table, JoinEntryKind kind) {
        for (const auto& key_map : table) {
            for (const auto& entry : key_map.second) {
                DownstreamView view;
                view.kind = kind;
                view.tree = key_map.first;
                view.interface = entry.first;
                view.expires_at = entry.second.expires_at;
                view.last_seen = entry.second.last_seen;
                view.persistent = entry.second.persistent;
                views.push_back(view);
            }
        }
    };
    append(impl_->shared_downstream, JoinEntryKind::SharedStarG);
    append(impl_->source_downstream, JoinEntryKind::SourceSG);
    append(impl_->rpt_downstream, JoinEntryKind::RptPruneSG);
    return views;
}

std::vector<UpstreamView> PimRouter::upstream_states() const {
    std::vector<UpstreamView> views;
    auto append = [&](const std::map<TreeKey, UpstreamState>& table) {
        for (const auto& entry : table) {
            const UpstreamState& state = entry.second;
            UpstreamView view;
            view.tree = state.key;
            view.shared_tree = state.shared_tree;
            view.rpt_prune_tree = state.rpt_tree;
            view.root = state.root;
            view.root_local = state.root_local;
            view.rpf_valid = state.rpf.valid;
            view.rpf_interface = state.rpf.interface;
            view.rpf_neighbor = state.rpf.neighbor;
            view.join_desired = state.desired;
            view.join_sent = state.sent;
            view.switch_initiated = state.switch_initiated;
            view.source_ready = state.source_ready;
            view.source_active = state.source_active;
            view.rpt_prune_desired = state.rpt_desired;
            view.rpt_prune_sent = state.rpt_sent || (state.rpt_tree && state.sent);
            view.last_transmission = state.last_send;
            views.push_back(view);
        }
    };
    append(impl_->shared_upstream);
    append(impl_->source_upstream);
    append(impl_->rpt_upstream);
    return views;
}

std::vector<AssertView> PimRouter::assert_states() const {
    std::vector<AssertView> views;
    for (const auto& entry : impl_->assert_states) {
        const AssertKey& key = entry.first;
        const AssertState& state = entry.second;
        AssertView view;
        view.context = key.tree.source == 0 ? AssertContext::SharedTree
                                            : AssertContext::SourceTree;
        view.tree = key.tree;
        view.interface = key.interface;
        view.phase = state.phase;
        view.winner = state.winner;
        view.winner_metric = state.winner_metric;
        view.local_metric = state.local_metric;
        view.expires_at = state.expires_at;
        views.push_back(view);
    }
    return views;
}

std::vector<FibEntryView> PimRouter::fib() const {
    const TimeMs now_value = impl_->now;
    std::vector<FibEntryView> entries;

    for (const auto& entry : impl_->shared_upstream) {
        const TreeKey& key = entry.first;
        if (key.source != 0) continue;
        FibEntryView view;
        view.key = key;
        view.source_tree = false;
        view.root = entry.second.root;
        view.incoming_interface = entry.second.rpf.interface;
        view.rpf_neighbor = entry.second.rpf.neighbor;
        view.outgoing_interfaces = impl_->shared_oil(key.group, 0, now_value);
        for (const auto& assert_entry : impl_->assert_states) {
            if (assert_entry.first.tree == key &&
                assert_entry.second.phase == AssertPhase::Lost &&
                assert_entry.second.expires_at > now_value)
                view.assert_blocked_interfaces.push_back(assert_entry.first.interface);
        }
        entries.push_back(view);
    }

    std::set<TreeKey> source_keys;
    for (const auto& entry : impl_->source_upstream)
        if (entry.first.source != 0) source_keys.insert(entry.first);
    for (const auto& entry : impl_->source_downstream)
        if (entry.first.source != 0) source_keys.insert(entry.first);
    for (const TreeKey& key : source_keys) {
        FibEntryView view;
        view.key = key;
        view.source_tree = true;
        auto upstream = impl_->source_upstream.find(key);
        view.root = key.source;
        if (upstream != impl_->source_upstream.end()) {
            view.incoming_interface = upstream->second.rpf.interface;
            view.rpf_neighbor = upstream->second.rpf.neighbor;
        }
        view.outgoing_interfaces = impl_->source_oil(key.group, key.source, now_value);
        for (const auto& assert_entry : impl_->assert_states) {
            if (assert_entry.first.tree == key &&
                assert_entry.second.phase == AssertPhase::Lost &&
                assert_entry.second.expires_at > now_value)
                view.assert_blocked_interfaces.push_back(assert_entry.first.interface);
        }
        entries.push_back(view);
    }
    return entries;
}

RouterStats PimRouter::stats() const { return impl_->stats; }

}  // namespace pimsm
