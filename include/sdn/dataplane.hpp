#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace sdn {

// ---------------------------------------------------------------------------
// Common types and status codes
// ---------------------------------------------------------------------------

enum class Status : std::uint8_t {
    Ok = 0,
    Truncated,
    InvalidVersion,
    InvalidOptionLength,
    InvalidOption,
    UnknownCriticalOption,
    BufferTooSmall,
    InvalidPacket,
    InvalidIpv4,
    FragmentedPacket,
    InvalidChecksum,
    UnsupportedProtocol,
    NoConnection,
    CapacityExceeded,
    PortPoolExhausted,
    OutOfWindow,
    InvalidTransition,
    InvalidArgument,
    ConfigError
};

const char* status_message(Status status) noexcept;

struct ByteView {
    const std::uint8_t* data{nullptr};
    std::size_t size{0};

    constexpr ByteView() noexcept = default;
    constexpr ByteView(const std::uint8_t* bytes, std::size_t length) noexcept
        : data(bytes), size(length) {}

    template <std::size_t N>
    constexpr explicit ByteView(const std::array<std::uint8_t, N>& bytes) noexcept
        : data(bytes.data()), size(N) {}

    explicit ByteView(const std::vector<std::uint8_t>& bytes) noexcept
        : data(bytes.data()), size(bytes.size()) {}

    [[nodiscard]] constexpr bool empty() const noexcept { return size == 0U; }
};

struct MutableByteView {
    std::uint8_t* data{nullptr};
    std::size_t size{0};

    constexpr MutableByteView() noexcept = default;
    constexpr MutableByteView(std::uint8_t* bytes, std::size_t length) noexcept
        : data(bytes), size(length) {}

    explicit MutableByteView(std::vector<std::uint8_t>& bytes) noexcept
        : data(bytes.data()), size(bytes.size()) {}

    [[nodiscard]] constexpr bool empty() const noexcept { return size == 0U; }
};

// IPv4 address stored in network byte order. to_u32() returns the address in
// host numeric form, for example 10.0.0.1 -> 0x0a000001.
struct Ipv4Address {
    std::array<std::uint8_t, 4> bytes{};

    constexpr Ipv4Address() noexcept = default;
    constexpr Ipv4Address(std::uint8_t a, std::uint8_t b, std::uint8_t c,
                          std::uint8_t d) noexcept
        : bytes{a, b, c, d} {}

    [[nodiscard]] static constexpr Ipv4Address from_u32(std::uint32_t value) noexcept {
        return Ipv4Address{static_cast<std::uint8_t>((value >> 24U) & 0xffU),
                           static_cast<std::uint8_t>((value >> 16U) & 0xffU),
                           static_cast<std::uint8_t>((value >> 8U) & 0xffU),
                           static_cast<std::uint8_t>(value & 0xffU)};
    }

    [[nodiscard]] constexpr std::uint32_t to_u32() const noexcept {
        return (static_cast<std::uint32_t>(bytes[0]) << 24U) |
               (static_cast<std::uint32_t>(bytes[1]) << 16U) |
               (static_cast<std::uint32_t>(bytes[2]) << 8U) |
               static_cast<std::uint32_t>(bytes[3]);
    }

    [[nodiscard]] std::string to_string() const;

    friend constexpr bool operator==(const Ipv4Address& lhs,
                                     const Ipv4Address& rhs) noexcept {
        return lhs.bytes[0] == rhs.bytes[0] &&
               lhs.bytes[1] == rhs.bytes[1] &&
               lhs.bytes[2] == rhs.bytes[2] &&
               lhs.bytes[3] == rhs.bytes[3];
    }
    friend constexpr bool operator!=(const Ipv4Address& lhs,
                                     const Ipv4Address& rhs) noexcept {
        return !(lhs == rhs);
    }
};

struct Endpoint {
    Ipv4Address address{};
    std::uint16_t port{0};

    friend constexpr bool operator==(const Endpoint& lhs,
                                     const Endpoint& rhs) noexcept {
        return lhs.address == rhs.address && lhs.port == rhs.port;
    }
    friend constexpr bool operator!=(const Endpoint& lhs,
                                     const Endpoint& rhs) noexcept {
        return !(lhs == rhs);
    }
};

// ---------------------------------------------------------------------------
// Geneve (RFC 8926)
// ---------------------------------------------------------------------------

struct GeneveOptionKey {
    std::uint16_t option_class{0};
    std::uint8_t option_type{0};

    friend constexpr bool operator==(const GeneveOptionKey& lhs,
                                     const GeneveOptionKey& rhs) noexcept {
        return lhs.option_class == rhs.option_class &&
               lhs.option_type == rhs.option_type;
    }
    friend constexpr bool operator!=(const GeneveOptionKey& lhs,
                                     const GeneveOptionKey& rhs) noexcept {
        return !(lhs == rhs);
    }
};

class GeneveOptionRegistry {
public:
    void allow(GeneveOptionKey key);
    void allow(std::uint16_t option_class, std::uint8_t option_type);
    void clear() noexcept;
    [[nodiscard]] bool contains(GeneveOptionKey key) const noexcept;
    [[nodiscard]] std::size_t size() const noexcept { return keys_.size(); }

private:
    std::vector<GeneveOptionKey> keys_;
};

struct GeneveOption {
    std::uint16_t option_class{0};
    std::uint8_t option_type{0};
    bool critical{false};
    std::vector<std::uint8_t> data;
};

struct GenevePacket {
    std::uint8_t version{0};
    bool oam{false};
    bool critical{false};
    std::uint16_t protocol_type{0x6558U};
    std::uint32_t vni{0};
    std::vector<GeneveOption> options;
    std::vector<std::uint8_t> payload;
};

struct GeneveDecodeResult {
    Status status{Status::Ok};
    GenevePacket packet;
    GeneveOptionKey rejected_option{};
    std::size_t bytes_consumed{0};
};

// Decodes and validates the complete Geneve header and every TLV. Unknown
// options with C=0 are ignored; unknown options with C=1 reject the packet.
// bytes_consumed is the base header plus the padded option area.
GeneveDecodeResult decode_geneve(ByteView bytes,
                                 const GeneveOptionRegistry& registry);
GeneveDecodeResult decode_geneve(ByteView bytes);

// Encodes a Geneve packet. The payload is appended after the 4-byte aligned
// option area. Malformed field values are rejected, never silently truncated.
Status encode_geneve(const GenevePacket& packet, std::vector<std::uint8_t>& out);

// ---------------------------------------------------------------------------
// Checksum helpers
// ---------------------------------------------------------------------------

// Standard Internet checksum (already complemented), suitable for an IPv4,
// ICMP, TCP, or UDP checksum field after that field has been zeroed.
std::uint16_t internet_checksum(ByteView bytes) noexcept;

// TCP/UDP checksum including the IPv4 pseudo-header. Zero the transport
// checksum field before generating a value; passing a complete valid segment
// returns zero, which is convenient for packet validation.
std::uint16_t transport_checksum(Ipv4Address source, Ipv4Address destination,
                                std::uint8_t protocol,
                                ByteView segment) noexcept;

// ---------------------------------------------------------------------------
// Stateful connection tracking and NAT
// ---------------------------------------------------------------------------

enum class PacketDirection : std::uint8_t { FromInternal, FromExternal };

enum class TransportProtocol : std::uint8_t {
    Tcp = 6,
    Udp = 17
};

// UDP entries use Established as their steady state; TCP follows the full
// handshake/teardown transition chain.
enum class TcpState : std::uint8_t {
    SynSent = 0,
    SynRecv,
    Established,
    FinWait,
    TimeWait,
    Closed
};

const char* tcp_state_name(TcpState state) noexcept;

struct DnatRule {
    TransportProtocol protocol{TransportProtocol::Tcp};
    Endpoint external_service{};
    Endpoint internal_destination{};
};

struct ConntrackConfig {
    std::uint32_t max_connections{65536U};

    std::uint64_t tcp_syn_timeout_ms{60000U};
    std::uint64_t tcp_established_timeout_ms{7440000U};
    std::uint64_t tcp_fin_wait_timeout_ms{120000U};
    std::uint64_t tcp_time_wait_timeout_ms{120000U};
    std::uint64_t tcp_closed_timeout_ms{1000U};
    std::uint64_t udp_timeout_ms{30000U};

    bool enable_snat{false};
    Ipv4Address snat_address{};
    std::uint16_t snat_port_min{40000U};
    std::uint16_t snat_port_max{40000U};
    bool preserve_source_port{false};
};

struct ConntrackEntryInfo {
    std::uint64_t id{0};
    TransportProtocol protocol{TransportProtocol::Tcp};

    // The two real peers. internal_endpoint is the protected-side host and
    // external_endpoint is the remote peer.
    Endpoint internal_endpoint{};
    Endpoint external_endpoint{};

    // The protected-side endpoint as seen on the external wire. It is the SNAT
    // source, the DNAT service address, or internal_endpoint when untranslated.
    Endpoint translated_local_endpoint{};

    TcpState state{TcpState::SynSent};
    bool internal_initiator{true};
    bool related_icmp_seen{false};

    bool wscale_internal_seen{false};
    bool wscale_external_seen{false};
    // RFC 7323 scaling is active only when both handshake SYNs carried WS.
    bool wscale_negotiated{false};
    std::uint8_t wscale_internal{0};
    std::uint8_t wscale_external{0};

    std::uint32_t highest_end_internal{0};
    std::uint32_t highest_end_external{0};
    std::uint32_t max_window_internal{0};
    std::uint32_t max_window_external{0};

    std::uint64_t created_ms{0};
    std::uint64_t last_seen_ms{0};
    std::uint64_t expires_at_ms{0};
};

struct ProcessResult {
    Status status{Status::Ok};
    std::uint64_t connection_id{0};
    TcpState state{TcpState::Established};
    bool related{false};
    bool translated{false};
};

class ConntrackTable {
public:
    explicit ConntrackTable(ConntrackConfig config = {});

    void set_time(std::uint64_t now_ms) noexcept;
    void advance_time(std::uint64_t delta_ms) noexcept;
    [[nodiscard]] std::uint64_t now_ms() const noexcept { return now_ms_; }

    Status add_dnat_rule(const DnatRule& rule);
    void clear_dnat_rules() noexcept;

    // Parser/translator entry point. On Status::Ok, `out` contains the packet
    // to forward. On error, `out` is cleared. ICMP errors become Related
    // Packets and are rewritten together with their embedded IP/transport
    // headers.
    ProcessResult process_packet(ByteView packet, PacketDirection direction,
                                 std::vector<std::uint8_t>& out);

    // Reclaims expired entries. TIME_WAIT moves to CLOSED first; CLOSED entries
    // are removed after tcp_closed_timeout_ms.
    std::size_t expire();
    [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }
    void clear() noexcept;

    [[nodiscard]] std::optional<ConntrackEntryInfo> entry(
        std::uint64_t id) const;
    [[nodiscard]] std::vector<ConntrackEntryInfo> entries() const;

private:
    struct TcpTrack {
        bool initialized{false};
        std::uint32_t next_seq{0};
        std::uint32_t highest_end{0};
        std::uint32_t max_window{0};
        std::uint32_t last_ack{0};
        std::uint8_t wscale{0};
        bool wscale_seen{false};
    };

    struct Connection {
        std::uint64_t id{0};
        TransportProtocol protocol{TransportProtocol::Tcp};
        Endpoint internal_endpoint{};
        Endpoint external_endpoint{};
        Endpoint translated_local_endpoint{};
        TcpState state{TcpState::SynSent};
        bool internal_initiator{true};
        bool related_icmp_seen{false};
        bool fin_internal{false};
        bool fin_external{false};
        TcpTrack internal_track{};
        TcpTrack external_track{};
        std::uint64_t created_ms{0};
        std::uint64_t last_seen_ms{0};
        std::uint64_t expires_at_ms{0};
    };

    [[nodiscard]] Connection* find_outbound(std::uint8_t protocol,
                                            const Endpoint& source,
                                            const Endpoint& destination);
    [[nodiscard]] Connection* find_inbound(std::uint8_t protocol,
                                           const Endpoint& source,
                                           const Endpoint& destination);
    [[nodiscard]] const DnatRule* match_dnat(std::uint8_t protocol,
                                             const Endpoint& destination) const;
    [[nodiscard]] Status allocate_snat_endpoint(const Endpoint& internal_source,
                                                std::uint8_t protocol,
                                                Endpoint& result) const;
    [[nodiscard]] std::uint64_t insert_entry(Connection entry);
    void erase_entry(std::uint64_t id);
    void refresh_timeout(Connection& entry);
    [[nodiscard]] std::uint64_t timeout_for(const Connection& entry) const;
    [[nodiscard]] bool entry_expired(const Connection& entry) const noexcept;
    [[nodiscard]] static std::uint64_t saturating_add(
        std::uint64_t value, std::uint64_t delta) noexcept;

    Status process_icmp(ByteView packet, PacketDirection direction,
                        std::vector<std::uint8_t>& out,
                        ProcessResult& result);
    Status process_transport(std::vector<std::uint8_t>& packet,
                             PacketDirection direction, ProcessResult& result);

    ConntrackConfig config_;
    std::vector<DnatRule> dnat_rules_;
    std::vector<Connection> entries_;
    std::uint64_t next_id_{1};
    std::uint64_t now_ms_{0};
};

}  // namespace sdn
