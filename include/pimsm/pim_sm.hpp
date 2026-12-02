#pragma once
#ifndef PIMSM_PIM_SM_HPP
#define PIMSM_PIM_SM_HPP

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace pimsm {

using Ipv4 = uint32_t;
using InterfaceId = uint32_t;
using TimeMs = int64_t;

constexpr Ipv4 kAllPimRouters = 0xe000000du;  // 224.0.0.13
constexpr TimeMs kForever = (static_cast<TimeMs>(1) << 62);

inline constexpr Ipv4 make_ipv4(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    return (static_cast<Ipv4>(a) << 24) |
           (static_cast<Ipv4>(b) << 16) |
           (static_cast<Ipv4>(c) << 8) |
           static_cast<Ipv4>(d);
}

std::string ipv4_to_string(Ipv4 address);
bool parse_ipv4(const std::string& text, Ipv4& address);
Ipv4 ipv4_prefix_mask(uint8_t prefix_length);
bool ipv4_matches_prefix(Ipv4 address, Ipv4 prefix, uint8_t prefix_length);

struct InterfaceConfig {
    InterfaceId id = 0;
    std::string name;
    Ipv4 address = 0;
    uint8_t prefix_length = 24;
    bool pim_enabled = true;
    bool multicast_enabled = true;
    bool enabled = true;
};

struct TimerProfile {
    TimeMs join_hold_ms = 210000;
    TimeMs join_refresh_ms = 60000;
    TimeMs assert_hold_ms = 180000;
    TimeMs assert_refresh_ms = 60000;
    TimeMs neighbor_hold_ms = 105000;
};

struct RouterConfig {
    std::string name;
    Ipv4 primary_address = 0;
    TimeMs start_time = 0;
    TimerProfile timers{};
};

struct UnicastRoute {
    Ipv4 destination = 0;
    uint8_t prefix_length = 32;
    Ipv4 next_hop = 0;  // Zero means a directly connected route.
    InterfaceId interface = 0;
    uint32_t preference = 100;  // Smaller administrative preference wins.
    uint32_t metric = 0;        // Smaller route metric wins.
    std::string protocol = "static";
};

struct RpfResult {
    bool valid = false;
    InterfaceId interface = 0;
    Ipv4 neighbor = 0;
    bool connected = false;
    uint32_t preference = 100;
    uint32_t metric = 0;
    std::string protocol;
};

class UnicastRoutingTable {
public:
    void add_route(const UnicastRoute& route);
    void replace_routes(std::vector<UnicastRoute> routes);
    void clear();

    RpfResult rpf(Ipv4 destination) const;
    const std::vector<UnicastRoute>& routes() const noexcept;

private:
    std::vector<UnicastRoute> routes_;
};

struct RpMapping {
    Ipv4 group_prefix = 0;
    uint8_t prefix_length = 32;
    Ipv4 rp = 0;
    uint32_t priority = 0;  // Smaller RP-set priority is preferred.
};

class RpMappingTable {
public:
    void replace_mappings(std::vector<RpMapping> mappings);
    Ipv4 select_rp(Ipv4 group) const;
    const std::vector<RpMapping>& mappings() const noexcept;

private:
    std::vector<RpMapping> mappings_;
};

struct TreeKey {
    Ipv4 group = 0;
    Ipv4 source = 0;  // Zero identifies (*,G).

    bool operator==(const TreeKey& other) const {
        return group == other.group && source == other.source;
    }

    bool operator<(const TreeKey& other) const {
        if (group != other.group) return group < other.group;
        return source < other.source;
    }

    std::string to_string() const;
};

enum class JoinEntryKind {
    SharedStarG,       // (*,G)
    SourceSG,          // (S,G)
    RptPruneSG        // (S,G,rpt)
};

struct JoinPruneEntry {
    Ipv4 group = 0;
    Ipv4 source = 0;
    bool wildcard_source = true;
    bool rpt = false;

    JoinEntryKind kind() const;

    static JoinPruneEntry shared_join(Ipv4 group);
    static JoinPruneEntry source_join(Ipv4 group, Ipv4 source);
    static JoinPruneEntry rpt_prune(Ipv4 group, Ipv4 source);
};

struct JoinPruneMessage {
    Ipv4 upstream_neighbor = 0;
    TimeMs hold_ms = 210000;
    std::vector<JoinPruneEntry> joins;
    std::vector<JoinPruneEntry> prunes;
};

struct AssertMetric {
    bool rpt_bit = false;  // true for Assert(*,G), false for Assert(S,G).
    uint32_t preference = 100;
    uint32_t route_metric = 0;
    Ipv4 ip_address = 0;
};

// Returns negative when left is preferred, zero for exact metric equality.
int compare_assert_metric(const AssertMetric& left, const AssertMetric& right);
bool assert_metric_better(const AssertMetric& candidate, const AssertMetric& current);

struct AssertMessage {
    Ipv4 group = 0;
    Ipv4 source = 0;  // May be the triggering source for (*,G); zero otherwise.
    Ipv4 sender_address = 0;
    bool rpt_bit = false;
    uint32_t metric_preference = 100;
    uint32_t route_metric = 0;
    Ipv4 assert_address = 0;
};

struct HelloMessage {
    TimeMs hold_ms = 105000;
    std::vector<Ipv4> neighbor_addresses;
};

struct PimMessage {
    enum class Type { Hello, JoinPrune, Assert };

    Type type = Type::JoinPrune;
    InterfaceId ingress_interface = 0;  // Filled by the delivery layer.
    Ipv4 source_address = 0;            // IP source address of the PIM packet.
    JoinPruneMessage join_prune;
    AssertMessage assert_message;
    HelloMessage hello;
};

struct DataPacket {
    Ipv4 group = 0;
    Ipv4 source = 0;
    uint64_t sequence = 0;
    InterfaceId ingress_interface = 0;
    Ipv4 ingress_neighbor = 0;
    uint8_t ttl = 64;
};

struct RegisterMessage {
    Ipv4 rp = 0;
    Ipv4 originator = 0;
    DataPacket packet;
    bool stop = false;
};

struct ControlAction {
    enum class Kind { PimMessage, Register, RegisterStop };

    Kind kind = Kind::PimMessage;
    PimMessage pim;
    RegisterMessage register_message;
    InterfaceId egress_interface = 0;
    Ipv4 destination = kAllPimRouters;
    std::string detail;
};

struct DataForwardResult {
    bool received = false;
    bool accepted = false;
    bool rpf_valid = false;
    bool used_shared_tree = false;
    bool used_source_tree = false;
    bool register_emitted = false;
    std::vector<InterfaceId> egress_interfaces;
    std::string reason;
};

enum class AssertPhase { NoInfo, Won, Lost };
enum class AssertContext { SharedTree, SourceTree };

struct DownstreamView {
    JoinEntryKind kind = JoinEntryKind::SharedStarG;
    TreeKey tree;
    InterfaceId interface = 0;
    TimeMs expires_at = 0;
    TimeMs last_seen = 0;
    bool persistent = false;
};

struct UpstreamView {
    TreeKey tree;
    bool shared_tree = false;
    bool rpt_prune_tree = false;
    Ipv4 root = 0;
    bool root_local = false;
    bool rpf_valid = false;
    InterfaceId rpf_interface = 0;
    Ipv4 rpf_neighbor = 0;
    bool join_desired = false;
    bool join_sent = false;
    bool switch_initiated = false;
    bool source_ready = false;
    bool source_active = false;
    bool rpt_prune_desired = false;
    bool rpt_prune_sent = false;
    TimeMs last_transmission = 0;
};

struct AssertView {
    AssertContext context = AssertContext::SourceTree;
    TreeKey tree;
    InterfaceId interface = 0;
    AssertPhase phase = AssertPhase::NoInfo;
    Ipv4 winner = 0;
    AssertMetric winner_metric;
    AssertMetric local_metric;
    TimeMs expires_at = 0;
};

struct FibEntryView {
    TreeKey key;
    bool source_tree = false;
    Ipv4 root = 0;
    InterfaceId incoming_interface = 0;
    Ipv4 rpf_neighbor = 0;
    std::vector<InterfaceId> outgoing_interfaces;
    std::vector<InterfaceId> assert_blocked_interfaces;
};

struct RouterStats {
    uint64_t data_packets_received = 0;
    uint64_t data_accepted = 0;
    uint64_t rpf_failures = 0;
    uint64_t pim_messages_received = 0;
    uint64_t join_prune_messages = 0;
    uint64_t assert_messages_received = 0;
    uint64_t asserts_sent = 0;
    uint64_t registers_received = 0;
    uint64_t registers_sent = 0;
    uint64_t register_stops_received = 0;
    uint64_t ignored_misaddressed = 0;
};

class PimRouter {
public:
    explicit PimRouter(RouterConfig config);
    ~PimRouter();
    PimRouter(const PimRouter&) = delete;
    PimRouter& operator=(const PimRouter&) = delete;
    PimRouter(PimRouter&&) noexcept;
    PimRouter& operator=(PimRouter&&) noexcept;

    const RouterConfig& config() const noexcept;
    bool has_address(Ipv4 address) const;
    const InterfaceConfig* interface_config(InterfaceId id) const;

    void add_interface(const InterfaceConfig& interface);
    bool set_interface_enabled(InterfaceId id, bool enabled);

    void replace_routes(std::vector<UnicastRoute> routes);
    void set_rp_mappings(std::vector<RpMapping> mappings);

    void add_local_receiver(InterfaceId interface, Ipv4 group, Ipv4 source = 0);
    void remove_local_receiver(InterfaceId interface, Ipv4 group, Ipv4 source = 0);

    void receive_pim(const PimMessage& message, TimeMs now);
    DataForwardResult receive_data(const DataPacket& packet, TimeMs now);
    DataForwardResult receive_register(const RegisterMessage& message, TimeMs now);
    void receive_register_stop(const RegisterMessage& message, TimeMs now);

    void request_assert(AssertContext context, Ipv4 group, Ipv4 source,
                       InterfaceId interface, TimeMs now);
    void tick(TimeMs now);

    std::vector<ControlAction> drain_actions();

    std::vector<DownstreamView> downstream_states() const;
    std::vector<UpstreamView> upstream_states() const;
    std::vector<AssertView> assert_states() const;
    std::vector<FibEntryView> fib() const;
    RouterStats stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pimsm

#endif  // PIMSM_PIM_SM_HPP
