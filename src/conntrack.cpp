#include "conntrack/conntrack.hpp"

#include <algorithm>
#include <limits>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace conntrack {
namespace {

constexpr std::uint32_t kMaximumPayloadLength = 0x3FFFFFFFU;
constexpr std::uint8_t kMaximumWindowScale = 14;

bool sequence_before(std::uint32_t lhs, std::uint32_t rhs) noexcept
{
    return static_cast<std::int32_t>(lhs - rhs) < 0;
}

bool sequence_before_or_equal(std::uint32_t lhs, std::uint32_t rhs) noexcept
{
    return !sequence_before(rhs, lhs);
}

bool sequence_after_or_equal(std::uint32_t lhs, std::uint32_t rhs) noexcept
{
    return !sequence_before(lhs, rhs);
}

std::uint32_t serial_max(std::uint32_t lhs, std::uint32_t rhs) noexcept
{
    return sequence_before(lhs, rhs) ? rhs : lhs;
}

std::uint64_t saturating_add(std::uint64_t lhs, std::uint64_t rhs) noexcept
{
    const std::uint64_t maximum = std::numeric_limits<std::uint64_t>::max();
    if (rhs > maximum - lhs) {
        return maximum;
    }
    return lhs + rhs;
}

std::uint32_t scaled_window(std::uint16_t window, bool scaled, std::uint16_t wscale) noexcept
{
    std::uint32_t result = static_cast<std::uint32_t>(window);
    if (scaled) {
        const std::uint16_t shift = std::min<std::uint16_t>(wscale, kMaximumWindowScale);
        result <<= shift;
    }
    return result;
}

std::size_t direction_index(Direction direction) noexcept
{
    return direction == Direction::ORIGINAL ? 0U : 1U;
}

std::optional<std::uint8_t> parse_decimal_octet(const std::string& text)
{
    if (text.empty() || text.size() > 3U) {
        return std::nullopt;
    }

    std::uint32_t value = 0;
    for (const char character : text) {
        if (character < '0' || character > '9') {
            return std::nullopt;
        }
        value = (value * 10U) + static_cast<std::uint32_t>(character - '0');
    }
    if (value > 255U) {
        return std::nullopt;
    }
    return static_cast<std::uint8_t>(value);
}

std::optional<IpAddress> parse_ipv4(const std::string& text)
{
    std::array<std::uint8_t, 4> octets{};
    std::size_t start = 0;
    std::size_t index = 0;

    while (start <= text.size()) {
        const std::size_t separator = text.find('.', start);
        const std::size_t end = separator == std::string::npos ? text.size() : separator;
        if (index >= octets.size()) {
            return std::nullopt;
        }
        const auto octet = parse_decimal_octet(text.substr(start, end - start));
        if (!octet.has_value()) {
            return std::nullopt;
        }
        octets[index] = *octet;
        ++index;
        if (separator == std::string::npos) {
            break;
        }
        start = separator + 1U;
    }

    if (index != octets.size()) {
        return std::nullopt;
    }
    return IpAddress::ipv4(octets[0], octets[1], octets[2], octets[3]);
}

int hexadecimal_value(char character) noexcept
{
    if (character >= '0' && character <= '9') {
        return static_cast<int>(character - '0');
    }
    if (character >= 'a' && character <= 'f') {
        return static_cast<int>(character - 'a') + 10;
    }
    if (character >= 'A' && character <= 'F') {
        return static_cast<int>(character - 'A') + 10;
    }
    return -1;
}

std::optional<std::uint16_t> parse_hex_group(const std::string& text)
{
    if (text.empty() || text.size() > 4U) {
        return std::nullopt;
    }

    std::uint32_t value = 0;
    for (const char character : text) {
        const int digit = hexadecimal_value(character);
        if (digit < 0) {
            return std::nullopt;
        }
        value = (value << 4U) | static_cast<std::uint32_t>(digit);
    }
    return static_cast<std::uint16_t>(value);
}

bool parse_ipv6_side(const std::string& text, std::vector<std::uint16_t>& groups)
{
    if (text.empty()) {
        return true;
    }

    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t separator = text.find(':', start);
        const std::size_t end = separator == std::string::npos ? text.size() : separator;
        const std::string token = text.substr(start, end - start);
        if (token.empty()) {
            return false;
        }

        if (token.find('.') != std::string::npos) {
            if (separator != std::string::npos) {
                return false;
            }
            const auto ipv4 = parse_ipv4(token);
            if (!ipv4.has_value()) {
                return false;
            }
            const auto& bytes = ipv4->bytes();
            const std::uint16_t high =
                static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[0]) << 8U)
                                           | static_cast<std::uint16_t>(bytes[1]));
            const std::uint16_t low =
                static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[2]) << 8U)
                                           | static_cast<std::uint16_t>(bytes[3]));
            groups.push_back(high);
            groups.push_back(low);
        } else {
            const auto group = parse_hex_group(token);
            if (!group.has_value()) {
                return false;
            }
            groups.push_back(*group);
        }

        if (separator == std::string::npos) {
            break;
        }
        start = separator + 1U;
    }
    return true;
}

std::optional<IpAddress> parse_ipv6(const std::string& text)
{
    if (text.empty() || text.find('%') != std::string::npos) {
        return std::nullopt;
    }

    const std::size_t compression = text.find("::");
    if (compression != std::string::npos
        && text.find("::", compression + 2U) != std::string::npos) {
        return std::nullopt;
    }

    std::vector<std::uint16_t> prefix;
    std::vector<std::uint16_t> suffix;
    if (compression == std::string::npos) {
        if (!parse_ipv6_side(text, prefix) || prefix.size() != 8U) {
            return std::nullopt;
        }
    } else {
        const std::string prefix_text = text.substr(0, compression);
        const std::string suffix_text = text.substr(compression + 2U);
        if (!parse_ipv6_side(prefix_text, prefix) || !parse_ipv6_side(suffix_text, suffix)) {
            return std::nullopt;
        }
        if (prefix.size() + suffix.size() >= 8U) {
            return std::nullopt;
        }
    }

    std::array<std::uint16_t, 8> groups{};
    for (std::size_t index = 0; index < prefix.size(); ++index) {
        groups[index] = prefix[index];
    }
    const std::size_t suffix_offset = 8U - suffix.size();
    for (std::size_t index = 0; index < suffix.size(); ++index) {
        groups[suffix_offset + index] = suffix[index];
    }

    std::array<std::uint8_t, 16> bytes{};
    for (std::size_t index = 0; index < groups.size(); ++index) {
        bytes[index * 2U] = static_cast<std::uint8_t>(groups[index] >> 8U);
        bytes[(index * 2U) + 1U] = static_cast<std::uint8_t>(groups[index] & 0x00FFU);
    }
    return IpAddress::ipv6(bytes);
}

std::string format_hex_group(std::uint16_t value)
{
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    bool started = false;
    for (int shift = 12; shift >= 0; shift -= 4) {
        const std::uint16_t nibble =
            static_cast<std::uint16_t>((value >> static_cast<unsigned int>(shift)) & 0x000FU);
        if (nibble != 0U || started || shift == 0) {
            result.push_back(digits[nibble]);
            started = true;
        }
    }
    return result;
}

bool valid_protocol(TransportProtocol protocol) noexcept
{
    return protocol == TransportProtocol::TCP || protocol == TransportProtocol::UDP;
}

Reason validate_packet(const Packet& packet) noexcept
{
    if (!valid_protocol(packet.tuple.protocol)) {
        return Reason::INVALID_PACKET;
    }
    if (packet.tuple.source.address.version() != packet.tuple.destination.address.version()) {
        return Reason::INVALID_PACKET;
    }
    if (packet.tuple.source.port == 0 || packet.tuple.destination.port == 0) {
        return Reason::INVALID_PACKET;
    }
    return Reason::NONE;
}

Reason validate_nat(const FiveTuple& original, const NatRule& nat_rule) noexcept
{
    if (nat_rule.has_source_address) {
        if (nat_rule.source_address.version() != original.source.address.version()
            || !nat_rule.source_port_range.valid()) {
            return Reason::INVALID_NAT;
        }
    }
    if (nat_rule.has_destination_address) {
        if (nat_rule.destination_address.version() != original.destination.address.version()) {
            return Reason::INVALID_NAT;
        }
        if (nat_rule.remap_destination_port && !nat_rule.destination_port_range.valid()) {
            return Reason::INVALID_NAT;
        }
    }
    return Reason::NONE;
}

std::vector<FiveTuple> tuple_aliases(const FiveTuple& original,
                                     const FiveTuple& translated_original,
                                     const FiveTuple& reply,
                                     const FiveTuple& pre_nat_reply)
{
    std::vector<FiveTuple> aliases;
    aliases.reserve(4);
    const FiveTuple candidates[] = {original, translated_original, reply, pre_nat_reply};
    for (const FiveTuple& candidate : candidates) {
        bool found = false;
        for (const FiveTuple& existing : aliases) {
            if (existing == candidate) {
                found = true;
                break;
            }
        }
        if (!found) {
            aliases.push_back(candidate);
        }
    }
    return aliases;
}

bool packet_starts_tcp_connection(const Packet& packet) noexcept
{
    return packet.tuple.protocol == TransportProtocol::TCP
        && (packet.tcp_flags & tcp_flag::SYN) != 0U
        && (packet.tcp_flags & tcp_flag::ACK) == 0U
        && (packet.tcp_flags & tcp_flag::RST) == 0U;
}

} // namespace

IpAddress IpAddress::ipv4(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) noexcept
{
    IpAddress address;
    address.version_ = IpVersion::IPv4;
    address.bytes_[0] = a;
    address.bytes_[1] = b;
    address.bytes_[2] = c;
    address.bytes_[3] = d;
    return address;
}

IpAddress IpAddress::ipv6(const std::array<std::uint8_t, 16>& bytes) noexcept
{
    IpAddress address;
    address.version_ = IpVersion::IPv6;
    address.bytes_ = bytes;
    return address;
}

std::optional<IpAddress> IpAddress::parse(const std::string& text)
{
    if (text.find(':') != std::string::npos) {
        return parse_ipv6(text);
    }
    return parse_ipv4(text);
}

std::string IpAddress::to_string() const
{
    if (version_ == IpVersion::IPv4) {
        return std::to_string(static_cast<unsigned int>(bytes_[0])) + "."
            + std::to_string(static_cast<unsigned int>(bytes_[1])) + "."
            + std::to_string(static_cast<unsigned int>(bytes_[2])) + "."
            + std::to_string(static_cast<unsigned int>(bytes_[3]));
    }

    std::array<std::uint16_t, 8> groups{};
    for (std::size_t index = 0; index < groups.size(); ++index) {
        groups[index] = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(bytes_[index * 2U]) << 8U)
            | static_cast<std::uint16_t>(bytes_[(index * 2U) + 1U]));
    }

    std::size_t best_start = groups.size();
    std::size_t best_length = 0;
    std::size_t index = 0;
    while (index < groups.size()) {
        if (groups[index] != 0U) {
            ++index;
            continue;
        }
        const std::size_t start = index;
        while (index < groups.size() && groups[index] == 0U) {
            ++index;
        }
        const std::size_t length = index - start;
        if (length > best_length && length >= 2U) {
            best_start = start;
            best_length = length;
        }
    }

    std::string result;
    if (best_start == groups.size()) {
        for (std::size_t group = 0; group < groups.size(); ++group) {
            if (group != 0U) {
                result.push_back(':');
            }
            result += format_hex_group(groups[group]);
        }
        return result;
    }

    for (std::size_t group = 0; group < best_start; ++group) {
        if (group != 0U) {
            result.push_back(':');
        }
        result += format_hex_group(groups[group]);
    }
    result += "::";
    for (std::size_t group = best_start + best_length; group < groups.size(); ++group) {
        if (group != best_start + best_length) {
            result.push_back(':');
        }
        result += format_hex_group(groups[group]);
    }
    return result;
}

bool operator==(const IpAddress& lhs, const IpAddress& rhs) noexcept
{
    return lhs.version_ == rhs.version_ && lhs.bytes_ == rhs.bytes_;
}

bool operator!=(const IpAddress& lhs, const IpAddress& rhs) noexcept
{
    return !(lhs == rhs);
}

bool operator<(const IpAddress& lhs, const IpAddress& rhs) noexcept
{
    if (lhs.version_ != rhs.version_) {
        return static_cast<std::uint8_t>(lhs.version_) < static_cast<std::uint8_t>(rhs.version_);
    }
    return lhs.bytes_ < rhs.bytes_;
}

std::size_t FiveTupleHash::operator()(const FiveTuple& tuple) const noexcept
{
    std::uint64_t hash = 1469598103934665603ULL;
    constexpr std::uint64_t prime = 1099511628211ULL;

    const auto mix = [&hash, prime](std::uint8_t value) {
        hash ^= static_cast<std::uint64_t>(value);
        hash *= prime;
    };

    mix(static_cast<std::uint8_t>(tuple.source.address.version()));
    for (const std::uint8_t byte : tuple.source.address.bytes()) {
        mix(byte);
    }
    mix(static_cast<std::uint8_t>(tuple.source.port >> 8U));
    mix(static_cast<std::uint8_t>(tuple.source.port & 0x00FFU));

    mix(static_cast<std::uint8_t>(tuple.destination.address.version()));
    for (const std::uint8_t byte : tuple.destination.address.bytes()) {
        mix(byte);
    }
    mix(static_cast<std::uint8_t>(tuple.destination.port >> 8U));
    mix(static_cast<std::uint8_t>(tuple.destination.port & 0x00FFU));
    mix(static_cast<std::uint8_t>(tuple.protocol));
    return static_cast<std::size_t>(hash);
}

NatRule NatRule::snat(const IpAddress& address, PortRange source_ports)
{
    NatRule rule;
    rule.mode = NatMode::SNAT;
    rule.has_source_address = true;
    rule.source_address = address;
    rule.source_port_range = source_ports;
    return rule;
}

NatRule NatRule::masquerade(const IpAddress& address, PortRange source_ports)
{
    NatRule rule;
    rule.mode = NatMode::MASQUERADE;
    rule.has_source_address = true;
    rule.source_address = address;
    rule.source_port_range = source_ports;
    return rule;
}

NatRule NatRule::dnat(const IpAddress& address)
{
    NatRule rule;
    rule.mode = NatMode::DNAT;
    rule.has_destination_address = true;
    rule.destination_address = address;
    return rule;
}

NatRule NatRule::dnat(const IpAddress& address, PortRange destination_ports)
{
    NatRule rule = dnat(address);
    rule.remap_destination_port = true;
    rule.destination_port_range = destination_ports;
    return rule;
}

const char* to_string(TcpState state) noexcept
{
    switch (state) {
    case TcpState::CLOSED:
        return "CLOSED";
    case TcpState::SYN_SENT:
        return "SYN_SENT";
    case TcpState::SYN_RECV:
        return "SYN_RECV";
    case TcpState::ESTABLISHED:
        return "ESTABLISHED";
    case TcpState::FIN_WAIT_1:
        return "FIN_WAIT_1";
    case TcpState::FIN_WAIT_2:
        return "FIN_WAIT_2";
    case TcpState::CLOSE_WAIT:
        return "CLOSE_WAIT";
    case TcpState::CLOSING:
        return "CLOSING";
    case TcpState::LAST_ACK:
        return "LAST_ACK";
    case TcpState::TIME_WAIT:
        return "TIME_WAIT";
    }
    return "UNKNOWN";
}

const char* to_string(UdpState state) noexcept
{
    return state == UdpState::UNREPLIED ? "UNREPLIED" : "REPLIED";
}

const char* to_string(Reason reason) noexcept
{
    switch (reason) {
    case Reason::NONE:
        return "NONE";
    case Reason::NEW_CONNECTION:
        return "NEW_CONNECTION";
    case Reason::MATCHED_CONNECTION:
        return "MATCHED_CONNECTION";
    case Reason::MATCHED_EXPECTATION:
        return "MATCHED_EXPECTATION";
    case Reason::INVALID_PACKET:
        return "INVALID_PACKET";
    case Reason::NO_CONNECTION:
        return "NO_CONNECTION";
    case Reason::OUT_OF_WINDOW:
        return "OUT_OF_WINDOW";
    case Reason::BLIND_RESET:
        return "BLIND_RESET";
    case Reason::RESET_ACCEPTED:
        return "RESET_ACCEPTED";
    case Reason::TABLE_FULL:
        return "TABLE_FULL";
    case Reason::TUPLE_CONFLICT:
        return "TUPLE_CONFLICT";
    case Reason::PORT_EXHAUSTED:
        return "PORT_EXHAUSTED";
    case Reason::EXPECTATION_LIMIT:
        return "EXPECTATION_LIMIT";
    case Reason::EXPECTATION_NOT_FOUND:
        return "EXPECTATION_NOT_FOUND";
    case Reason::MASTER_NOT_FOUND:
        return "MASTER_NOT_FOUND";
    case Reason::INVALID_NAT:
        return "INVALID_NAT";
    }
    return "UNKNOWN";
}

std::uint64_t TimeoutPolicy::for_tcp_state(TcpState state) const noexcept
{
    switch (state) {
    case TcpState::CLOSED:
        return closed_ms;
    case TcpState::SYN_SENT:
        return syn_sent_ms;
    case TcpState::SYN_RECV:
        return syn_recv_ms;
    case TcpState::ESTABLISHED:
        return established_ms;
    case TcpState::FIN_WAIT_1:
    case TcpState::FIN_WAIT_2:
    case TcpState::CLOSING:
    case TcpState::LAST_ACK:
        return fin_wait_ms;
    case TcpState::CLOSE_WAIT:
        return close_wait_ms;
    case TcpState::TIME_WAIT:
        return time_wait_ms;
    }
    return established_ms;
}

std::uint64_t TimeoutPolicy::for_udp_state(UdpState state) const noexcept
{
    return state == UdpState::UNREPLIED ? udp_unreplied_ms : udp_replied_ms;
}

void TimeoutPolicy::set_tcp_state(TcpState state, std::uint64_t timeout_ms) noexcept
{
    switch (state) {
    case TcpState::CLOSED:
        closed_ms = timeout_ms;
        break;
    case TcpState::SYN_SENT:
        syn_sent_ms = timeout_ms;
        break;
    case TcpState::SYN_RECV:
        syn_recv_ms = timeout_ms;
        break;
    case TcpState::ESTABLISHED:
        established_ms = timeout_ms;
        break;
    case TcpState::FIN_WAIT_1:
    case TcpState::FIN_WAIT_2:
    case TcpState::CLOSING:
    case TcpState::LAST_ACK:
        fin_wait_ms = timeout_ms;
        break;
    case TcpState::CLOSE_WAIT:
        close_wait_ms = timeout_ms;
        break;
    case TcpState::TIME_WAIT:
        time_wait_ms = timeout_ms;
        break;
    }
}

bool ExpectationPattern::matches(const FiveTuple& candidate) const noexcept
{
    if (candidate.protocol != tuple.protocol) {
        return false;
    }
    if (candidate.source.address != tuple.source.address
        || candidate.destination.address != tuple.destination.address) {
        return false;
    }
    if (!wildcard_source_port && candidate.source.port != tuple.source.port) {
        return false;
    }
    if (!wildcard_destination_port && candidate.destination.port != tuple.destination.port) {
        return false;
    }
    return true;
}

Connection::Connection(std::uint64_t id,
                       FiveTuple original,
                       FiveTuple translated_original,
                       FiveTuple reply,
                       FiveTuple pre_nat_reply,
                       NatRule nat_rule,
                       std::uint64_t now_ms,
                       std::uint64_t master_connection_id,
                       const TimeoutPolicy& timeouts)
    : id_(id)
    , protocol_(original.protocol)
    , original_(original)
    , translated_original_(translated_original)
    , reply_(reply)
    , pre_nat_reply_(pre_nat_reply)
    , nat_rule_(nat_rule)
    , master_connection_id_(master_connection_id)
    , created_at_ms_(now_ms)
    , last_seen_ms_(now_ms)
    , expires_at_ms_(saturating_add(now_ms, timeouts.for_tcp_state(TcpState::CLOSED)))
{
}

const TcpDirectionState& Connection::tcp_direction(Direction direction) const noexcept
{
    return tcp_[direction_index(direction)];
}

bool Connection::is_evictable() const noexcept
{
    return protocol_ == TransportProtocol::TCP
        && (tcp_state_ == TcpState::SYN_SENT || tcp_state_ == TcpState::TIME_WAIT);
}

Packet Connection::translate(const Packet& packet, Direction direction) const
{
    Packet translated = packet;
    if (direction == Direction::ORIGINAL) {
        if (nat_rule_.has_source_address) {
            translated.tuple.source = translated_original_.source;
        }
        if (nat_rule_.has_destination_address) {
            translated.tuple.destination = translated_original_.destination;
        }
    } else {
        if (nat_rule_.has_destination_address) {
            translated.tuple.source = original_.destination;
        }
        if (nat_rule_.has_source_address) {
            translated.tuple.destination = original_.source;
        }
    }
    return translated;
}

std::uint32_t Connection::effective_peer_window(Direction sender_direction) const noexcept
{
    const TcpDirectionState& receiver = tcp_[direction_index(opposite(sender_direction))];
    return scaled_window(receiver.last_window, receiver.wscale_seen, receiver.wscale);
}

bool Connection::sequence_valid(std::uint32_t sequence,
                                std::uint32_t end,
                                std::uint32_t length,
                                std::uint32_t rcv_nxt,
                                std::uint32_t window) const noexcept
{
    if (window == 0U) {
        if (length == 0U) {
            return sequence == rcv_nxt;
        }
        return length == 1U && sequence == rcv_nxt - 1U;
    }

    const std::uint32_t effective = window;
    if (length == 0U) {
        if (sequence == rcv_nxt) {
            return true;
        }
        const std::uint32_t upper = rcv_nxt + effective;
        const std::uint32_t lower = rcv_nxt - effective;
        const bool in_forward = sequence_after_or_equal(sequence, rcv_nxt)
            && sequence_before(sequence, upper);
        const bool in_retransmit = sequence_before(sequence, rcv_nxt)
            && sequence_after_or_equal(sequence, lower);
        return in_forward || in_retransmit;
    }

    const std::uint32_t upper = rcv_nxt + effective;
    return sequence_before(sequence, upper) && sequence_before(rcv_nxt, end);
}

void Connection::set_tcp_state(TcpState state,
                               const TimeoutPolicy& timeouts,
                               std::uint64_t now_ms) noexcept
{
    if (tcp_state_ == state) {
        return;
    }
    tcp_state_ = state;
    refresh_timeout(timeouts, now_ms);
}

void Connection::refresh_timeout(const TimeoutPolicy& timeouts, std::uint64_t now_ms)
{
    last_seen_ms_ = now_ms;
    std::uint64_t timeout_ms = timeouts.for_tcp_state(tcp_state_);
    if (protocol_ == TransportProtocol::UDP) {
        timeout_ms = timeouts.for_udp_state(udp_state_);
    }
    expires_at_ms_ = saturating_add(now_ms, timeout_ms);
}

void Connection::accept_udp(Direction direction, const TimeoutPolicy& timeouts, std::uint64_t now_ms)
{
    if (direction == Direction::REPLY) {
        udp_state_ = UdpState::REPLIED;
    }
    refresh_timeout(timeouts, now_ms);
}

Connection::TcpEvaluation Connection::accept_tcp(const Packet& packet,
                                                 Direction direction,
                                                 const TimeoutPolicy& timeouts,
                                                 std::uint64_t now_ms)
{
    TcpEvaluation evaluation;
    TcpDirectionState& sender = tcp_[direction_index(direction)];
    TcpDirectionState& peer = tcp_[direction_index(opposite(direction))];

    const bool syn = (packet.tcp_flags & tcp_flag::SYN) != 0U;
    const bool ack = (packet.tcp_flags & tcp_flag::ACK) != 0U;
    const bool rst = (packet.tcp_flags & tcp_flag::RST) != 0U;
    const bool fin = (packet.tcp_flags & tcp_flag::FIN) != 0U;

    const bool strict_reset_state = tcp_state_ == TcpState::SYN_RECV
        || tcp_state_ == TcpState::ESTABLISHED
        || tcp_state_ == TcpState::FIN_WAIT_1
        || tcp_state_ == TcpState::FIN_WAIT_2
        || tcp_state_ == TcpState::CLOSE_WAIT
        || tcp_state_ == TcpState::CLOSING
        || tcp_state_ == TcpState::LAST_ACK
        || tcp_state_ == TcpState::TIME_WAIT;

    if (rst) {
        const bool exact_sequence = sender.initialized && packet.sequence == sender.rcv_nxt;
        bool accepted_reset = exact_sequence;
        if (tcp_state_ == TcpState::SYN_SENT) {
            accepted_reset = exact_sequence
                || (ack && sender.initialized && packet.acknowledgment == sender.rcv_nxt);
        } else if (strict_reset_state) {
            accepted_reset = exact_sequence;
        }

        if (!accepted_reset) {
            evaluation.accepted = false;
            evaluation.reset_rejected = true;
            evaluation.reason = Reason::BLIND_RESET;
            return evaluation;
        }

        set_tcp_state(TcpState::CLOSED, timeouts, now_ms);
        refresh_timeout(timeouts, now_ms);
        evaluation.reset_accepted = true;
        evaluation.reason = Reason::RESET_ACCEPTED;
        return evaluation;
    }

    if (packet.payload_length > kMaximumPayloadLength) {
        evaluation.accepted = false;
        evaluation.reason = Reason::INVALID_PACKET;
        return evaluation;
    }

    std::uint32_t length = packet.payload_length;
    if (syn) {
        ++length;
    }
    if (fin) {
        ++length;
    }
    const std::uint32_t end = packet.sequence + length;

    const bool handshake_state = tcp_state_ == TcpState::CLOSED
        || tcp_state_ == TcpState::SYN_SENT
        || tcp_state_ == TcpState::SYN_RECV;
    if (syn && handshake_state && !sender.wscale_seen
        && packet.tcp_options.has_window_scale) {
        sender.wscale = std::min<std::uint8_t>(packet.tcp_options.window_scale, kMaximumWindowScale);
        sender.wscale_seen = true;
    }

    const bool established_like = tcp_state_ == TcpState::ESTABLISHED
        || tcp_state_ == TcpState::FIN_WAIT_1
        || tcp_state_ == TcpState::FIN_WAIT_2
        || tcp_state_ == TcpState::CLOSE_WAIT
        || tcp_state_ == TcpState::CLOSING
        || tcp_state_ == TcpState::LAST_ACK
        || tcp_state_ == TcpState::TIME_WAIT;

    if (established_like && !syn) {
        if (!sender.initialized) {
            evaluation.accepted = false;
            evaluation.out_of_window = true;
            evaluation.reason = Reason::OUT_OF_WINDOW;
            return evaluation;
        }
        const std::uint32_t window = effective_peer_window(direction);
        if (!sequence_valid(packet.sequence, end, length, sender.rcv_nxt, window)) {
            evaluation.accepted = false;
            evaluation.out_of_window = true;
            evaluation.reason = Reason::OUT_OF_WINDOW;
            return evaluation;
        }
    } else if (!syn && (tcp_state_ == TcpState::SYN_SENT || tcp_state_ == TcpState::SYN_RECV)) {
        if (sender.initialized && packet.sequence != sender.rcv_nxt) {
            evaluation.accepted = false;
            evaluation.out_of_window = true;
            evaluation.reason = Reason::OUT_OF_WINDOW;
            return evaluation;
        }
    }

    if (tcp_state_ == TcpState::SYN_RECV && direction == Direction::ORIGINAL && ack && !syn) {
        if (!peer.initialized || packet.acknowledgment != peer.rcv_nxt) {
            evaluation.accepted = false;
            evaluation.out_of_window = true;
            evaluation.reason = Reason::OUT_OF_WINDOW;
            return evaluation;
        }
    }

    const bool first_segment = !sender.initialized;
    if (first_segment) {
        sender.initialized = true;
        sender.rcv_nxt = end;
    } else if (sequence_before_or_equal(packet.sequence, sender.rcv_nxt)
               && sequence_before(sender.rcv_nxt, end)) {
        sender.rcv_nxt = end;
    }

    sender.last_ack = packet.acknowledgment;
    sender.last_window = packet.window;
    const std::uint32_t advertised =
        scaled_window(packet.window, sender.wscale_seen, sender.wscale);
    sender.td_maxwin = std::max(sender.td_maxwin, advertised);
    if (first_segment) {
        sender.td_end = end;
        sender.td_maxend = packet.sequence + advertised;
    } else {
        sender.td_end = serial_max(sender.td_end, end);
        sender.td_maxend = serial_max(sender.td_maxend, packet.sequence + advertised);
    }

    if (tcp_state_ == TcpState::CLOSED && syn) {
        tcp_state_ = TcpState::SYN_SENT;
    }
    if (tcp_state_ == TcpState::SYN_SENT && direction == Direction::REPLY && syn) {
        tcp_state_ = TcpState::SYN_RECV;
    }

    if (ack && peer.fin_seen) {
        const std::uint32_t fin_end = peer.fin_seq + 1U;
        if (sequence_after_or_equal(packet.acknowledgment, fin_end)) {
            peer.fin_acked = true;
        }
    }

    if (tcp_state_ == TcpState::SYN_RECV && direction == Direction::ORIGINAL && ack && !syn) {
        tcp_state_ = TcpState::ESTABLISHED;
    }

    if (fin) {
        if (!sender.fin_seen) {
            sender.fin_seen = true;
            sender.fin_seq = packet.sequence + packet.payload_length;
        }
    }

    const TcpState previous = tcp_state_;
    switch (tcp_state_) {
    case TcpState::ESTABLISHED:
        if (fin) {
            tcp_state_ = direction == Direction::ORIGINAL ? TcpState::FIN_WAIT_1
                                                          : TcpState::CLOSE_WAIT;
        }
        break;
    case TcpState::FIN_WAIT_1:
        if (fin && direction == Direction::REPLY) {
            tcp_state_ = tcp_[direction_index(Direction::ORIGINAL)].fin_acked
                ? TcpState::TIME_WAIT
                : TcpState::CLOSING;
        } else if (ack && direction == Direction::REPLY
                   && tcp_[direction_index(Direction::ORIGINAL)].fin_acked) {
            tcp_state_ = TcpState::FIN_WAIT_2;
        }
        break;
    case TcpState::FIN_WAIT_2:
        if (fin && direction == Direction::REPLY) {
            tcp_state_ = TcpState::TIME_WAIT;
        }
        break;
    case TcpState::CLOSE_WAIT:
        if (fin && direction == Direction::ORIGINAL) {
            tcp_state_ = TcpState::LAST_ACK;
        }
        break;
    case TcpState::CLOSING:
        if (ack && direction == Direction::ORIGINAL
            && tcp_[direction_index(Direction::REPLY)].fin_acked) {
            tcp_state_ = TcpState::TIME_WAIT;
        }
        break;
    case TcpState::LAST_ACK:
        if (ack && direction == Direction::REPLY
            && tcp_[direction_index(Direction::ORIGINAL)].fin_acked) {
            tcp_state_ = TcpState::TIME_WAIT;
        }
        break;
    default:
        break;
    }

    if (previous != tcp_state_) {
        refresh_timeout(timeouts, now_ms);
    } else {
        refresh_timeout(timeouts, now_ms);
    }
    return evaluation;
}

struct ConntrackTable::Impl {
    struct Allocation {
        bool ok = false;
        Reason reason = Reason::NONE;
        FiveTuple translated_original{};
        FiveTuple reply{};
        FiveTuple pre_nat_reply{};
    };

    explicit Impl(Config value)
        : config(value)
    {
    }

    Config config;
    Stats stats;
    std::uint64_t next_connection_id = 1;
    std::uint64_t next_expectation_id = 1;
    std::unordered_map<std::uint64_t, std::unique_ptr<Connection>> connections;
    std::unordered_map<FiveTuple, std::uint64_t, FiveTupleHash> tuple_index;
    std::unordered_map<std::uint64_t, Expectation> expectations;
    std::unordered_map<std::uint64_t, std::set<std::uint64_t>> expectations_by_master;
    std::set<std::pair<std::uint64_t, std::uint64_t>> connection_timeouts;
    std::set<std::pair<std::uint64_t, std::uint64_t>> expectation_timeouts;

    bool at_capacity() const noexcept
    {
        return config.max_connections != 0 && connections.size() >= config.max_connections;
    }

    void reschedule_connection(std::uint64_t connection_id, std::uint64_t old_deadline)
    {
        const auto connection = connections.find(connection_id);
        if (connection == connections.end()) {
            return;
        }
        connection_timeouts.erase(std::make_pair(old_deadline, connection_id));
        connection_timeouts.insert(std::make_pair(
            connection->second->expires_at_ms(), connection_id));
    }

    bool alias_available(const FiveTuple& tuple, std::uint64_t ignored_connection) const
    {
        const auto iterator = tuple_index.find(tuple);
        return iterator == tuple_index.end() || iterator->second == ignored_connection;
    }

    static std::uint16_t select_port(const PortRange& range, std::uint16_t requested, std::uint32_t offset)
    {
        const std::uint32_t first = range.first;
        const std::uint32_t width = range.size();
        const std::uint32_t start_value = range.contains(requested) ? requested : first;
        const std::uint32_t relative = (start_value - first + offset) % width;
        return static_cast<std::uint16_t>(first + relative);
    }

    Allocation allocate(const FiveTuple& original,
                         const NatRule& nat_rule,
                         std::uint64_t ignored_connection)
    {
        Allocation result;
        if (!nat_rule.has_source_address && !nat_rule.has_destination_address) {
            const FiveTuple reply = original.reverse();
            if (!alias_available(original, ignored_connection)
                || !alias_available(reply, ignored_connection)) {
                result.reason = Reason::TUPLE_CONFLICT;
                return result;
            }
            result.ok = true;
            result.translated_original = original;
            result.reply = reply;
            result.pre_nat_reply = reply;
            return result;
        }

        const std::uint32_t source_count =
            nat_rule.has_source_address ? nat_rule.source_port_range.size() : 1U;
        const std::uint32_t destination_count =
            (nat_rule.has_destination_address && nat_rule.remap_destination_port)
            ? nat_rule.destination_port_range.size()
            : 1U;

        if (source_count == 0U || destination_count == 0U) {
            result.reason = Reason::INVALID_NAT;
            return result;
        }

        bool had_collision = false;
        for (std::uint32_t source_offset = 0; source_offset < source_count; ++source_offset) {
            for (std::uint32_t destination_offset = 0;
                 destination_offset < destination_count;
                 ++destination_offset) {
                FiveTuple translated = original;
                if (nat_rule.has_source_address) {
                    translated.source.address = nat_rule.source_address;
                    translated.source.port = select_port(
                        nat_rule.source_port_range, original.source.port, source_offset);
                }
                if (nat_rule.has_destination_address) {
                    translated.destination.address = nat_rule.destination_address;
                    if (nat_rule.remap_destination_port) {
                        translated.destination.port = select_port(
                            nat_rule.destination_port_range,
                            original.destination.port,
                            destination_offset);
                    }
                }

                const FiveTuple reply = translated.reverse();
                const FiveTuple pre_nat_reply = original.reverse();
                const std::vector<FiveTuple> aliases =
                    tuple_aliases(original, translated, reply, pre_nat_reply);

                bool available = true;
                for (const FiveTuple& alias : aliases) {
                    if (!alias_available(alias, ignored_connection)) {
                        available = false;
                        break;
                    }
                }
                if (!available) {
                    had_collision = true;
                    ++stats.port_collisions;
                    continue;
                }

                result.ok = true;
                result.translated_original = translated;
                result.reply = reply;
                result.pre_nat_reply = pre_nat_reply;
                return result;
            }
        }

        result.reason = had_collision
            && (nat_rule.has_source_address
                || (nat_rule.has_destination_address && nat_rule.remap_destination_port))
            ? Reason::PORT_EXHAUSTED
            : Reason::TUPLE_CONFLICT;
        return result;
    }

    std::uint64_t select_eviction_candidate(std::uint64_t protected_connection) const
    {
        std::uint64_t selected = 0;
        for (const auto& entry : connections) {
            const std::uint64_t id = entry.first;
            const Connection& connection = *entry.second;
            if (id == protected_connection || !connection.is_evictable()) {
                continue;
            }
            if (selected == 0) {
                selected = id;
                continue;
            }
            const Connection& current = *connections.at(selected);
            if (config.eviction_policy == EvictionPolicy::FIFO) {
                if (id < selected) {
                    selected = id;
                }
            } else {
                if (connection.last_seen_ms() < current.last_seen_ms()
                    || (connection.last_seen_ms() == current.last_seen_ms() && id < selected)) {
                    selected = id;
                }
            }
        }
        return selected;
    }

    void remove_expectation_internal(std::uint64_t expectation_id, bool expired)
    {
        const auto iterator = expectations.find(expectation_id);
        if (iterator == expectations.end()) {
            return;
        }
        const std::uint64_t master = iterator->second.master_connection_id;
        const auto master_iterator = expectations_by_master.find(master);
        if (master_iterator != expectations_by_master.end()) {
            master_iterator->second.erase(expectation_id);
            if (master_iterator->second.empty()) {
                expectations_by_master.erase(master_iterator);
            }
        }
        expectation_timeouts.erase(
            std::make_pair(iterator->second.expires_at_ms, expectation_id));
        expectations.erase(iterator);
        if (expired) {
            ++stats.expectations_expired;
        }
    }

    void remove_expectations_for_master(std::uint64_t master_connection_id)
    {
        const auto iterator = expectations_by_master.find(master_connection_id);
        if (iterator == expectations_by_master.end()) {
            return;
        }
        const std::set<std::uint64_t> ids = iterator->second;
        expectations_by_master.erase(iterator);
        for (const std::uint64_t id : ids) {
            const auto expectation = expectations.find(id);
            if (expectation != expectations.end()) {
                expectation_timeouts.erase(
                    std::make_pair(expectation->second.expires_at_ms, id));
                expectations.erase(expectation);
            }
        }
    }

    void erase_connection(std::uint64_t connection_id, bool expired)
    {
        const auto iterator = connections.find(connection_id);
        if (iterator == connections.end()) {
            return;
        }
        const Connection& connection = *iterator->second;
        const std::vector<FiveTuple> aliases = tuple_aliases(
            connection.original_,
            connection.translated_original_,
            connection.reply_,
            connection.pre_nat_reply_);
        for (const FiveTuple& alias : aliases) {
            const auto tuple = tuple_index.find(alias);
            if (tuple != tuple_index.end() && tuple->second == connection_id) {
                tuple_index.erase(tuple);
            }
        }
        remove_expectations_for_master(connection_id);
        connection_timeouts.erase(std::make_pair(connection.expires_at_ms(), connection_id));
        connections.erase(iterator);
        if (expired) {
            ++stats.connections_expired;
        } else {
            ++stats.connections_destroyed;
        }
    }

    std::size_t expire_internal(std::uint64_t now_ms)
    {
        std::size_t expired_count = 0;
        while (!connection_timeouts.empty()
               && connection_timeouts.begin()->first <= now_ms) {
            const std::pair<std::uint64_t, std::uint64_t> key = *connection_timeouts.begin();
            const std::uint64_t connection_id = key.second;
            const auto connection = connections.find(connection_id);
            if (connection == connections.end()
                || connection->second->expires_at_ms() != key.first) {
                connection_timeouts.erase(connection_timeouts.begin());
                continue;
            }
            erase_connection(connection_id, true);
            ++expired_count;
        }

        while (!expectation_timeouts.empty()
               && expectation_timeouts.begin()->first <= now_ms) {
            const std::pair<std::uint64_t, std::uint64_t> key = *expectation_timeouts.begin();
            const std::uint64_t expectation_id = key.second;
            const auto expectation = expectations.find(expectation_id);
            if (expectation == expectations.end()
                || expectation->second.expires_at_ms != key.first) {
                expectation_timeouts.erase(expectation_timeouts.begin());
                continue;
            }
            remove_expectation_internal(expectation_id, true);
            ++expired_count;
        }
        return expired_count;
    }

    CreationResult create_internal(const Packet& packet,
                                   std::uint64_t now_ms,
                                   const NatRule& nat_rule,
                                   std::uint64_t master_connection_id)
    {
        CreationResult result;
        const Reason packet_reason = validate_packet(packet);
        if (packet_reason != Reason::NONE) {
            result.reason = packet_reason;
            return result;
        }
        if (packet.tuple.protocol == TransportProtocol::TCP
            && !packet_starts_tcp_connection(packet)) {
            result.reason = Reason::NO_CONNECTION;
            return result;
        }
        const Reason nat_reason = validate_nat(packet.tuple, nat_rule);
        if (nat_reason != Reason::NONE) {
            result.reason = nat_reason;
            return result;
        }

        std::uint64_t evicted = 0;
        if (at_capacity()) {
            if (!config.early_drop) {
                result.reason = Reason::TABLE_FULL;
                ++stats.table_full_drops;
                return result;
            }
            evicted = select_eviction_candidate(master_connection_id);
            if (evicted == 0) {
                result.reason = Reason::TABLE_FULL;
                ++stats.table_full_drops;
                return result;
            }
        }

        const Allocation allocation = allocate(packet.tuple, nat_rule, evicted);
        if (!allocation.ok) {
            result.reason = allocation.reason;
            return result;
        }

        if (evicted != 0) {
            erase_connection(evicted, false);
            ++stats.early_drops;
            result.early_drop = true;
            result.evicted_connection_id = evicted;
        }

        const std::uint64_t id = next_connection_id++;
        auto connection = std::unique_ptr<Connection>(new Connection(
            id,
            packet.tuple,
            allocation.translated_original,
            allocation.reply,
            allocation.pre_nat_reply,
            nat_rule,
            now_ms,
            master_connection_id,
            config.timeouts));

        bool accepted = true;
        if (connection->protocol() == TransportProtocol::TCP) {
            const Connection::TcpEvaluation evaluation =
                connection->accept_tcp(packet, Direction::ORIGINAL, config.timeouts, now_ms);
            accepted = evaluation.accepted;
            if (!accepted) {
                result.reason = evaluation.reason;
                return result;
            }
        } else {
            connection->accept_udp(Direction::ORIGINAL, config.timeouts, now_ms);
        }

        const std::vector<FiveTuple> aliases = tuple_aliases(
            connection->original_,
            connection->translated_original_,
            connection->reply_,
            connection->pre_nat_reply_);
        for (const FiveTuple& alias : aliases) {
            if (!alias_available(alias, 0)) {
                result.reason = Reason::TUPLE_CONFLICT;
                return result;
            }
        }
        for (const FiveTuple& alias : aliases) {
            tuple_index.emplace(alias, id);
        }

        connections.emplace(id, std::move(connection));
        connection_timeouts.insert(std::make_pair(
            connections.at(id)->expires_at_ms(), id));
        ++stats.connections_created;
        result.created = true;
        result.reason = Reason::NEW_CONNECTION;
        result.connection_id = id;
        return result;
    }

    std::optional<std::uint64_t> matching_expectation(const FiveTuple& tuple,
                                                       std::uint64_t now_ms)
    {
        std::optional<std::uint64_t> selected;
        std::uint64_t selected_expiry = std::numeric_limits<std::uint64_t>::max();
        std::vector<std::uint64_t> expired;
        for (const auto& entry : expectations) {
            if (entry.second.expires_at_ms <= now_ms) {
                expired.push_back(entry.first);
                continue;
            }
            if (!entry.second.pattern.matches(tuple)) {
                continue;
            }
            if (!selected.has_value() || entry.second.expires_at_ms < selected_expiry
                || (entry.second.expires_at_ms == selected_expiry && entry.first < *selected)) {
                selected = entry.first;
                selected_expiry = entry.second.expires_at_ms;
            }
        }
        for (const std::uint64_t id : expired) {
            remove_expectation_internal(id, true);
        }
        return selected;
    }
};

ConntrackTable::ConntrackTable(Config config)
    : impl_(new Impl(config))
{
}

ConntrackTable::~ConntrackTable() = default;

ConntrackTable::ConntrackTable(ConntrackTable&&) noexcept = default;

ConntrackTable& ConntrackTable::operator=(ConntrackTable&&) noexcept = default;

ProcessResult ConntrackTable::process(const Packet& packet,
                                      std::uint64_t now_ms,
                                      const NatRule& nat_rule)
{
    (void)impl_->expire_internal(now_ms);

    ProcessResult result;
    result.translated = packet;

    const auto tuple = impl_->tuple_index.find(packet.tuple);
    if (tuple != impl_->tuple_index.end()) {
        const auto connection_iterator = impl_->connections.find(tuple->second);
        if (connection_iterator == impl_->connections.end()) {
            result.reason = Reason::NO_CONNECTION;
            return result;
        }

        Connection& connection = *connection_iterator->second;
        const Direction direction = direction_for(connection, packet.tuple);
        const std::uint64_t old_deadline = connection.expires_at_ms();
        result.direction = direction;
        result.connection_id = connection.id();
        result.translated = connection.translate(packet, direction);

        if (connection.protocol() == TransportProtocol::TCP) {
            const Connection::TcpEvaluation evaluation =
                connection.accept_tcp(packet, direction, impl_->config.timeouts, now_ms);
            if (!evaluation.accepted) {
                result.accepted = false;
                result.reason = evaluation.reason;
                result.reset_rejected = evaluation.reset_rejected;
                if (evaluation.reset_rejected) {
                    ++impl_->stats.blind_resets;
                }
                if (evaluation.out_of_window) {
                    ++impl_->stats.out_of_window;
                }
                return result;
            }
            impl_->reschedule_connection(connection.id(), old_deadline);
            result.accepted = true;
            result.reason = evaluation.reset_accepted ? Reason::RESET_ACCEPTED
                                                      : Reason::MATCHED_CONNECTION;
            result.connection_closed = evaluation.reset_accepted;
            if (evaluation.reset_accepted) {
                ++impl_->stats.resets_accepted;
            }
        } else {
            connection.accept_udp(direction, impl_->config.timeouts, now_ms);
            impl_->reschedule_connection(connection.id(), old_deadline);
            result.accepted = true;
            result.reason = Reason::MATCHED_CONNECTION;
        }
        return result;
    }

    std::optional<std::uint64_t> expectation_id =
        impl_->matching_expectation(packet.tuple, now_ms);
    NatRule selected_nat = nat_rule;
    std::uint64_t master_connection_id = 0;
    if (expectation_id.has_value()) {
        const auto expectation = impl_->expectations.find(*expectation_id);
        if (expectation != impl_->expectations.end()) {
            selected_nat = expectation->second.nat_rule;
            master_connection_id = expectation->second.master_connection_id;
        }
    }

    const CreationResult creation =
        impl_->create_internal(packet, now_ms, selected_nat, master_connection_id);
    result.created = creation.created;
    result.early_drop = creation.early_drop;
    result.evicted_connection_id = creation.evicted_connection_id;
    result.reason = creation.reason;
    if (!creation.created) {
        result.accepted = false;
        return result;
    }

    result.accepted = true;
    result.connection_id = creation.connection_id;
    if (expectation_id.has_value()) {
        result.reason = Reason::MATCHED_EXPECTATION;
        const auto expectation = impl_->expectations.find(*expectation_id);
        if (expectation != impl_->expectations.end() && expectation->second.single_use) {
            impl_->remove_expectation_internal(*expectation_id, false);
        }
    }

    const auto connection = impl_->connections.find(creation.connection_id);
    if (connection != impl_->connections.end()) {
        result.direction = Direction::ORIGINAL;
        result.translated = connection->second->translate(packet, Direction::ORIGINAL);
    }
    return result;
}

CreationResult ConntrackTable::create_connection(const Packet& packet,
                                                  std::uint64_t now_ms,
                                                  const NatRule& nat_rule)
{
    (void)impl_->expire_internal(now_ms);
    return impl_->create_internal(packet, now_ms, nat_rule, 0);
}

bool ConntrackTable::destroy(std::uint64_t connection_id)
{
    if (impl_->connections.find(connection_id) == impl_->connections.end()) {
        return false;
    }
    impl_->erase_connection(connection_id, false);
    return true;
}

std::size_t ConntrackTable::expire(std::uint64_t now_ms)
{
    return impl_->expire_internal(now_ms);
}

Connection* ConntrackTable::find(std::uint64_t connection_id) noexcept
{
    const auto iterator = impl_->connections.find(connection_id);
    return iterator == impl_->connections.end() ? nullptr : iterator->second.get();
}

const Connection* ConntrackTable::find(std::uint64_t connection_id) const noexcept
{
    const auto iterator = impl_->connections.find(connection_id);
    return iterator == impl_->connections.end() ? nullptr : iterator->second.get();
}

const Connection* ConntrackTable::lookup(const FiveTuple& tuple) const noexcept
{
    const auto iterator = impl_->tuple_index.find(tuple);
    if (iterator == impl_->tuple_index.end()) {
        return nullptr;
    }
    const auto connection = impl_->connections.find(iterator->second);
    return connection == impl_->connections.end() ? nullptr : connection->second.get();
}

Direction ConntrackTable::direction_for(const Connection& connection,
                                        const FiveTuple& tuple) const noexcept
{
    if (tuple == connection.original_tuple() || tuple == connection.translated_original_tuple()) {
        return Direction::ORIGINAL;
    }
    return Direction::REPLY;
}

std::optional<std::uint64_t> ConntrackTable::add_expectation(
    std::uint64_t master_connection_id,
    const ExpectationRequest& request,
    std::uint64_t now_ms)
{
    (void)impl_->expire_internal(now_ms);
    if (impl_->connections.find(master_connection_id) == impl_->connections.end()) {
        return std::nullopt;
    }
    const FiveTuple& expected = request.pattern.tuple;
    if (!valid_protocol(expected.protocol)
        || expected.source.address.version() != expected.destination.address.version()
        || (!request.pattern.wildcard_source_port && expected.source.port == 0)
        || (!request.pattern.wildcard_destination_port && expected.destination.port == 0)
        || validate_nat(expected, request.nat_rule) != Reason::NONE) {
        return std::nullopt;
    }
    if (impl_->config.max_expectations != 0
        && impl_->expectations.size() >= impl_->config.max_expectations) {
        return std::nullopt;
    }

    Expectation expectation;
    expectation.id = impl_->next_expectation_id++;
    expectation.master_connection_id = master_connection_id;
    expectation.pattern = request.pattern;
    expectation.nat_rule = request.nat_rule;
    expectation.expires_at_ms = saturating_add(now_ms, request.ttl_ms);
    expectation.single_use = request.single_use;

    const std::uint64_t id = expectation.id;
    impl_->expectations.emplace(id, expectation);
    impl_->expectations_by_master[master_connection_id].insert(id);
    impl_->expectation_timeouts.insert(
        std::make_pair(expectation.expires_at_ms, id));
    ++impl_->stats.expectations_created;
    return id;
}

std::optional<std::uint64_t> ConntrackTable::add_expectation(
    std::uint64_t master_connection_id,
    const FiveTuple& expected_tuple,
    const NatRule& nat_rule,
    std::uint64_t ttl_ms,
    std::uint64_t now_ms)
{
    ExpectationRequest request;
    request.pattern.tuple = expected_tuple;
    request.nat_rule = nat_rule;
    request.ttl_ms = ttl_ms;
    request.single_use = true;
    return add_expectation(master_connection_id, request, now_ms);
}

bool ConntrackTable::remove_expectation(std::uint64_t expectation_id)
{
    if (impl_->expectations.find(expectation_id) == impl_->expectations.end()) {
        return false;
    }
    impl_->remove_expectation_internal(expectation_id, false);
    return true;
}

const Expectation* ConntrackTable::find_expectation(std::uint64_t expectation_id) const noexcept
{
    const auto iterator = impl_->expectations.find(expectation_id);
    return iterator == impl_->expectations.end() ? nullptr : &iterator->second;
}

std::size_t ConntrackTable::size() const noexcept
{
    return impl_->connections.size();
}

bool ConntrackTable::empty() const noexcept
{
    return impl_->connections.empty();
}

bool ConntrackTable::full() const noexcept
{
    return impl_->at_capacity();
}

std::size_t ConntrackTable::capacity() const noexcept
{
    return impl_->config.max_connections;
}

std::size_t ConntrackTable::expectation_count() const noexcept
{
    return impl_->expectations.size();
}

std::optional<std::uint64_t> ConntrackTable::next_expiration_ms() const noexcept
{
    std::optional<std::uint64_t> next;
    if (!impl_->connection_timeouts.empty()) {
        next = impl_->connection_timeouts.begin()->first;
    }
    if (!impl_->expectation_timeouts.empty()
        && (!next.has_value() || impl_->expectation_timeouts.begin()->first < *next)) {
        next = impl_->expectation_timeouts.begin()->first;
    }
    return next;
}

const Config& ConntrackTable::config() const noexcept
{
    return impl_->config;
}

const Stats& ConntrackTable::stats() const noexcept
{
    return impl_->stats;
}

} // namespace conntrack
