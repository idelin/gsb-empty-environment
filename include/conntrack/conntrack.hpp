#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace conntrack {

enum class IpVersion : std::uint8_t {
    IPv4 = 4,
    IPv6 = 6,
};

enum class TransportProtocol : std::uint8_t {
    TCP = 6,
    UDP = 17,
};

enum class Direction : std::uint8_t {
    ORIGINAL = 0,
    REPLY = 1,
};

inline Direction opposite(Direction direction) noexcept
{
    return direction == Direction::ORIGINAL ? Direction::REPLY : Direction::ORIGINAL;
}

class IpAddress {
public:
    IpAddress() noexcept = default;

    static IpAddress ipv4(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) noexcept;
    static IpAddress ipv6(const std::array<std::uint8_t, 16>& bytes) noexcept;
    static std::optional<IpAddress> parse(const std::string& text);

    IpVersion version() const noexcept { return version_; }
    bool is_ipv4() const noexcept { return version_ == IpVersion::IPv4; }
    bool is_ipv6() const noexcept { return version_ == IpVersion::IPv6; }
    const std::array<std::uint8_t, 16>& bytes() const noexcept { return bytes_; }

    std::string to_string() const;

    friend bool operator==(const IpAddress& lhs, const IpAddress& rhs) noexcept;
    friend bool operator!=(const IpAddress& lhs, const IpAddress& rhs) noexcept;
    friend bool operator<(const IpAddress& lhs, const IpAddress& rhs) noexcept;

private:
    IpVersion version_ = IpVersion::IPv4;
    std::array<std::uint8_t, 16> bytes_{};
};

struct Endpoint {
    IpAddress address{};
    std::uint16_t port = 0;

    friend bool operator==(const Endpoint& lhs, const Endpoint& rhs) noexcept
    {
        return lhs.address == rhs.address && lhs.port == rhs.port;
    }

    friend bool operator!=(const Endpoint& lhs, const Endpoint& rhs) noexcept
    {
        return !(lhs == rhs);
    }

    friend bool operator<(const Endpoint& lhs, const Endpoint& rhs) noexcept
    {
        if (lhs.address != rhs.address) {
            return lhs.address < rhs.address;
        }
        return lhs.port < rhs.port;
    }
};

struct FiveTuple {
    Endpoint source{};
    Endpoint destination{};
    TransportProtocol protocol = TransportProtocol::TCP;

    FiveTuple reverse() const noexcept
    {
        FiveTuple result{};
        result.source = destination;
        result.destination = source;
        result.protocol = protocol;
        return result;
    }

    friend bool operator==(const FiveTuple& lhs, const FiveTuple& rhs) noexcept
    {
        return lhs.source == rhs.source
            && lhs.destination == rhs.destination
            && lhs.protocol == rhs.protocol;
    }

    friend bool operator!=(const FiveTuple& lhs, const FiveTuple& rhs) noexcept
    {
        return !(lhs == rhs);
    }

    friend bool operator<(const FiveTuple& lhs, const FiveTuple& rhs) noexcept
    {
        if (lhs.source != rhs.source) {
            return lhs.source < rhs.source;
        }
        if (lhs.destination != rhs.destination) {
            return lhs.destination < rhs.destination;
        }
        return static_cast<std::uint8_t>(lhs.protocol) < static_cast<std::uint8_t>(rhs.protocol);
    }
};

struct FiveTupleHash {
    std::size_t operator()(const FiveTuple& tuple) const noexcept;
};

enum class NatMode : std::uint8_t {
    NONE = 0,
    SNAT = 1,
    DNAT = 2,
    MASQUERADE = 3,
};

struct PortRange {
    std::uint16_t first = 1024;
    std::uint16_t last = 65535;

    bool valid() const noexcept { return first != 0 && first <= last; }
    bool contains(std::uint16_t port) const noexcept { return port >= first && port <= last; }
    std::uint32_t size() const noexcept
    {
        if (!valid()) {
            return 0;
        }
        return static_cast<std::uint32_t>(last) - static_cast<std::uint32_t>(first) + 1U;
    }
};

struct NatRule {
    NatMode mode = NatMode::NONE;
    bool has_source_address = false;
    bool has_destination_address = false;
    bool remap_destination_port = false;
    IpAddress source_address{};
    IpAddress destination_address{};
    PortRange source_port_range{1024, 65535};
    PortRange destination_port_range{1, 65535};

    bool active() const noexcept { return has_source_address || has_destination_address; }

    static NatRule snat(const IpAddress& address,
                        PortRange source_ports = PortRange{1024, 65535});
    static NatRule masquerade(const IpAddress& address,
                              PortRange source_ports = PortRange{1024, 65535});
    static NatRule dnat(const IpAddress& address);
    static NatRule dnat(const IpAddress& address, PortRange destination_ports);
};

namespace tcp_flag {
constexpr std::uint8_t FIN = 0x01U;
constexpr std::uint8_t SYN = 0x02U;
constexpr std::uint8_t RST = 0x04U;
constexpr std::uint8_t PSH = 0x08U;
constexpr std::uint8_t ACK = 0x10U;
constexpr std::uint8_t URG = 0x20U;
constexpr std::uint8_t ECE = 0x40U;
constexpr std::uint8_t CWR = 0x80U;
} // namespace tcp_flag

struct TcpOptions {
    bool has_window_scale = false;
    std::uint8_t window_scale = 0;
};

struct Packet {
    FiveTuple tuple{};
    std::uint32_t sequence = 0;
    std::uint32_t acknowledgment = 0;
    std::uint16_t window = 0;
    std::uint8_t tcp_flags = 0;
    std::uint32_t payload_length = 0;
    TcpOptions tcp_options{};
};

enum class TcpState : std::uint8_t {
    CLOSED = 0,
    SYN_SENT = 1,
    SYN_RECV = 2,
    ESTABLISHED = 3,
    FIN_WAIT_1 = 4,
    FIN_WAIT_2 = 5,
    CLOSE_WAIT = 6,
    CLOSING = 7,
    LAST_ACK = 8,
    TIME_WAIT = 9,
};

enum class UdpState : std::uint8_t {
    UNREPLIED = 0,
    REPLIED = 1,
};

const char* to_string(TcpState state) noexcept;
const char* to_string(UdpState state) noexcept;

struct TcpDirectionState {
    std::uint32_t rcv_nxt = 0;
    std::uint32_t td_end = 0;
    std::uint32_t td_maxend = 0;
    std::uint32_t td_maxwin = 0;
    std::uint32_t last_ack = 0;
    std::uint16_t last_window = 0;
    std::uint16_t wscale = 0;
    bool wscale_seen = false;
    bool initialized = false;
    bool fin_seen = false;
    bool fin_acked = false;
    std::uint32_t fin_seq = 0;
};

struct TimeoutPolicy {
    std::uint64_t syn_sent_ms = 120000;
    std::uint64_t syn_recv_ms = 60000;
    std::uint64_t established_ms = 432000000;
    std::uint64_t fin_wait_ms = 120000;
    std::uint64_t close_wait_ms = 120000;
    std::uint64_t time_wait_ms = 120000;
    std::uint64_t closed_ms = 10000;
    std::uint64_t udp_unreplied_ms = 30000;
    std::uint64_t udp_replied_ms = 120000;

    std::uint64_t for_tcp_state(TcpState state) const noexcept;
    std::uint64_t for_udp_state(UdpState state) const noexcept;
    void set_tcp_state(TcpState state, std::uint64_t timeout_ms) noexcept;
};

enum class EvictionPolicy : std::uint8_t {
    FIFO = 0,
    LRU = 1,
};

struct Config {
    std::size_t max_connections = 65536;
    std::size_t max_expectations = 4096;
    bool early_drop = true;
    EvictionPolicy eviction_policy = EvictionPolicy::LRU;
    TimeoutPolicy timeouts{};
};

enum class Reason : std::uint8_t {
    NONE = 0,
    NEW_CONNECTION,
    MATCHED_CONNECTION,
    MATCHED_EXPECTATION,
    INVALID_PACKET,
    NO_CONNECTION,
    OUT_OF_WINDOW,
    BLIND_RESET,
    RESET_ACCEPTED,
    TABLE_FULL,
    TUPLE_CONFLICT,
    PORT_EXHAUSTED,
    EXPECTATION_LIMIT,
    EXPECTATION_NOT_FOUND,
    MASTER_NOT_FOUND,
    INVALID_NAT,
};

const char* to_string(Reason reason) noexcept;

struct Stats {
    std::uint64_t connections_created = 0;
    std::uint64_t connections_expired = 0;
    std::uint64_t connections_destroyed = 0;
    std::uint64_t expectations_created = 0;
    std::uint64_t expectations_expired = 0;
    std::uint64_t early_drops = 0;
    std::uint64_t table_full_drops = 0;
    std::uint64_t port_collisions = 0;
    std::uint64_t blind_resets = 0;
    std::uint64_t out_of_window = 0;
    std::uint64_t resets_accepted = 0;
};

struct ProcessResult {
    bool accepted = false;
    bool created = false;
    bool early_drop = false;
    bool reset_rejected = false;
    bool connection_closed = false;
    Reason reason = Reason::NONE;
    std::uint64_t connection_id = 0;
    std::uint64_t evicted_connection_id = 0;
    Direction direction = Direction::ORIGINAL;
    Packet translated{};
};

struct CreationResult {
    bool created = false;
    bool early_drop = false;
    Reason reason = Reason::NONE;
    std::uint64_t connection_id = 0;
    std::uint64_t evicted_connection_id = 0;
};

struct ExpectationPattern {
    FiveTuple tuple{};
    bool wildcard_source_port = false;
    bool wildcard_destination_port = false;

    bool matches(const FiveTuple& candidate) const noexcept;
};

struct ExpectationRequest {
    ExpectationPattern pattern{};
    NatRule nat_rule{};
    std::uint64_t ttl_ms = 30000;
    bool single_use = true;
};

struct Expectation {
    std::uint64_t id = 0;
    std::uint64_t master_connection_id = 0;
    ExpectationPattern pattern{};
    NatRule nat_rule{};
    std::uint64_t expires_at_ms = 0;
    bool single_use = true;
};

class Connection {
public:
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    Connection(Connection&&) = delete;
    Connection& operator=(Connection&&) = delete;
    ~Connection() = default;

    std::uint64_t id() const noexcept { return id_; }
    TransportProtocol protocol() const noexcept { return protocol_; }
    const FiveTuple& original_tuple() const noexcept { return original_; }
    const FiveTuple& translated_original_tuple() const noexcept { return translated_original_; }
    const FiveTuple& reply_tuple() const noexcept { return reply_; }
    const FiveTuple& pre_nat_reply_tuple() const noexcept { return pre_nat_reply_; }
    const NatRule& nat_rule() const noexcept { return nat_rule_; }
    std::uint64_t master_connection_id() const noexcept { return master_connection_id_; }

    TcpState tcp_state() const noexcept { return tcp_state_; }
    UdpState udp_state() const noexcept { return udp_state_; }
    const TcpDirectionState& tcp_direction(Direction direction) const noexcept;

    std::uint64_t created_at_ms() const noexcept { return created_at_ms_; }
    std::uint64_t last_seen_ms() const noexcept { return last_seen_ms_; }
    std::uint64_t expires_at_ms() const noexcept { return expires_at_ms_; }

    bool is_established() const noexcept { return protocol_ == TransportProtocol::TCP && tcp_state_ == TcpState::ESTABLISHED; }
    bool is_evictable() const noexcept;

    Packet translate(const Packet& packet, Direction direction) const;

private:
    friend class ConntrackTable;

    struct TcpEvaluation {
        bool accepted = true;
        bool reset_rejected = false;
        bool reset_accepted = false;
        bool out_of_window = false;
        Reason reason = Reason::NONE;
    };

    Connection(std::uint64_t id,
               FiveTuple original,
               FiveTuple translated_original,
               FiveTuple reply,
               FiveTuple pre_nat_reply,
               NatRule nat_rule,
               std::uint64_t now_ms,
               std::uint64_t master_connection_id,
               const TimeoutPolicy& timeouts);

    TcpEvaluation accept_tcp(const Packet& packet, Direction direction, const TimeoutPolicy& timeouts, std::uint64_t now_ms);
    void accept_udp(Direction direction, const TimeoutPolicy& timeouts, std::uint64_t now_ms);
    void refresh_timeout(const TimeoutPolicy& timeouts, std::uint64_t now_ms);
    void set_tcp_state(TcpState state, const TimeoutPolicy& timeouts, std::uint64_t now_ms) noexcept;
    std::uint32_t effective_peer_window(Direction sender_direction) const noexcept;
    bool sequence_valid(std::uint32_t sequence,
                        std::uint32_t end,
                        std::uint32_t length,
                        std::uint32_t rcv_nxt,
                        std::uint32_t window) const noexcept;

    std::uint64_t id_ = 0;
    TransportProtocol protocol_ = TransportProtocol::TCP;
    FiveTuple original_{};
    FiveTuple translated_original_{};
    FiveTuple reply_{};
    FiveTuple pre_nat_reply_{};
    NatRule nat_rule_{};
    std::uint64_t master_connection_id_ = 0;
    TcpState tcp_state_ = TcpState::CLOSED;
    UdpState udp_state_ = UdpState::UNREPLIED;
    std::array<TcpDirectionState, 2> tcp_{};
    std::uint64_t created_at_ms_ = 0;
    std::uint64_t last_seen_ms_ = 0;
    std::uint64_t expires_at_ms_ = 0;
};

class ConntrackTable {
public:
    explicit ConntrackTable(Config config = Config{});
    ~ConntrackTable();

    ConntrackTable(const ConntrackTable&) = delete;
    ConntrackTable& operator=(const ConntrackTable&) = delete;
    ConntrackTable(ConntrackTable&&) noexcept;
    ConntrackTable& operator=(ConntrackTable&&) noexcept;

    ProcessResult process(const Packet& packet, std::uint64_t now_ms, const NatRule& nat_rule = NatRule{});
    CreationResult create_connection(const Packet& packet,
                                     std::uint64_t now_ms,
                                     const NatRule& nat_rule = NatRule{});

    bool destroy(std::uint64_t connection_id);
    std::size_t expire(std::uint64_t now_ms);

    Connection* find(std::uint64_t connection_id) noexcept;
    const Connection* find(std::uint64_t connection_id) const noexcept;
    const Connection* lookup(const FiveTuple& tuple) const noexcept;
    Direction direction_for(const Connection& connection, const FiveTuple& tuple) const noexcept;

    std::optional<std::uint64_t> add_expectation(std::uint64_t master_connection_id,
                                                 const ExpectationRequest& request,
                                                 std::uint64_t now_ms);
    std::optional<std::uint64_t> add_expectation(std::uint64_t master_connection_id,
                                                 const FiveTuple& expected_tuple,
                                                 const NatRule& nat_rule,
                                                 std::uint64_t ttl_ms,
                                                 std::uint64_t now_ms);
    bool remove_expectation(std::uint64_t expectation_id);
    const Expectation* find_expectation(std::uint64_t expectation_id) const noexcept;

    std::size_t size() const noexcept;
    bool empty() const noexcept;
    bool full() const noexcept;
    std::size_t capacity() const noexcept;
    std::size_t expectation_count() const noexcept;
    std::optional<std::uint64_t> next_expiration_ms() const noexcept;
    const Config& config() const noexcept;
    const Stats& stats() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace conntrack

namespace std {

template <>
struct hash<conntrack::FiveTuple> {
    std::size_t operator()(const conntrack::FiveTuple& tuple) const noexcept
    {
        return conntrack::FiveTupleHash{}(tuple);
    }
};

} // namespace std
