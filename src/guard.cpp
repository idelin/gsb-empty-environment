#include "vswitch/guard/guard.hpp"

#include <cstdio>
#include <cstring>
#include <sstream>
#include <utility>

namespace vswitch {
namespace guard {

namespace {

uint16_t read_be16(const uint8_t* pointer) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(pointer[0]) << 8) |
                                static_cast<uint16_t>(pointer[1]));
}

uint32_t read_be32(const uint8_t* pointer) noexcept {
    return (static_cast<uint32_t>(pointer[0]) << 24) |
           (static_cast<uint32_t>(pointer[1]) << 16) |
           (static_cast<uint32_t>(pointer[2]) << 8) |
           static_cast<uint32_t>(pointer[3]);
}

bool range_within(size_t offset, size_t length, size_t end) noexcept {
    return offset <= end && length <= end - offset;
}

class ChecksumAccumulator {
public:
    void add_word(uint16_t word) noexcept { sum_ += word; }

    void add_bytes(const uint8_t* pointer, size_t length) noexcept {
        size_t index = 0;
        for (; index + 2 <= length; index += 2) {
            add_word(read_be16(pointer + index));
        }
        if (index < length) {
            add_word(static_cast<uint16_t>(static_cast<uint16_t>(pointer[index]) << 8));
        }
    }

    uint16_t finish() noexcept {
        while (sum_ > 0xFFFFu) {
            sum_ = (sum_ & 0xFFFFu) + (sum_ >> 16);
        }
        return static_cast<uint16_t>(~static_cast<uint16_t>(sum_));
    }

private:
    uint64_t sum_ = 0;
};

void mark_malformed(FrameReport& report, Reason reason, std::string detail) {
    report.well_formed = false;
    report.parse_reason = reason;
    report.parse_detail = std::move(detail);
}

bool walk_icmp_options(const uint8_t* frame, size_t options_start, size_t message_end,
                       FrameReport& report) {
    size_t option_offset = options_start;
    while (option_offset < message_end) {
        if (!range_within(option_offset, 2, message_end)) {
            mark_malformed(report, Reason::MalformedFrame, "ICMPv6 option header truncated");
            return false;
        }
        uint8_t option_length_field = frame[option_offset + 1];
        if (option_length_field == 0) {
            mark_malformed(report, Reason::MalformedFrame, "ICMPv6 option length field is zero");
            return false;
        }
        size_t option_length = static_cast<size_t>(option_length_field) * 8u;
        if (!range_within(option_offset, option_length, message_end)) {
            mark_malformed(report, Reason::MalformedFrame, "ICMPv6 option overruns message");
            return false;
        }
        option_offset += option_length;
    }
    return true;
}

void parse_router_advertisement(FrameReport& report, const uint8_t* frame) {
    const size_t offset = report.icmp_offset;
    const size_t length = report.icmp_length;

    report.ra.emplace();
    RaInfo& ra = *report.ra;

    ra.cur_hop_limit = frame[offset + 4];
    ra.flags = frame[offset + 5];
    ra.router_lifetime = read_be16(frame + offset + 6);
    ra.reachable_time = read_be32(frame + offset + 8);
    ra.retrans_timer = read_be32(frame + offset + 12);
    ra.stored_checksum = report.icmp_checksum;
    ra.computed_checksum =
        compute_icmpv6_checksum(report.ip_src, report.ip_dst, frame + offset, length);
    ra.checksum_valid = (ra.computed_checksum == ra.stored_checksum);

    const size_t options_end = offset + length;
    size_t option_offset = offset + 16;
    while (option_offset < options_end) {
        if (!range_within(option_offset, 2, options_end)) {
            mark_malformed(report, Reason::MalformedFrame, "RA option header truncated");
            return;
        }
        uint8_t option_type = frame[option_offset];
        uint8_t option_length_field = frame[option_offset + 1];
        if (option_length_field == 0) {
            mark_malformed(report, Reason::MalformedFrame, "RA option length field is zero");
            return;
        }
        size_t option_length = static_cast<size_t>(option_length_field) * 8u;
        if (!range_within(option_offset, option_length, options_end)) {
            mark_malformed(report, Reason::MalformedFrame, "RA option overruns RA message");
            return;
        }

        if (option_type == kIcmp6OptionPrefixInformation) {
            if (option_length < 32) {
                mark_malformed(report, Reason::MalformedFrame, "Prefix Information option too short");
                return;
            }
            PrefixOptionInfo prefix_option;
            prefix_option.option_offset = option_offset;
            prefix_option.prefix_length = frame[option_offset + 2];
            prefix_option.flags = frame[option_offset + 3];
            prefix_option.valid_lifetime = read_be32(frame + option_offset + 4);
            prefix_option.preferred_lifetime = read_be32(frame + option_offset + 8);
            std::memcpy(prefix_option.prefix.data(), frame + option_offset + 16, 16);
            if (prefix_option.prefix_length > 128) {
                mark_malformed(report, Reason::MalformedFrame, "Prefix length exceeds 128 bits");
                return;
            }
            ra.prefixes.push_back(prefix_option);
        } else if (option_type == kIcmp6OptionRdnss) {
            if (option_length < 8 || ((option_length - 8) % 16u) != 0) {
                mark_malformed(report, Reason::MalformedFrame, "RDNSS option length inconsistent");
                return;
            }
            RdnssOptionInfo rdnss;
            rdnss.option_offset = option_offset;
            rdnss.lifetime = read_be32(frame + option_offset + 4);
            size_t server_count = (option_length - 8) / 16u;
            for (size_t index = 0; index < server_count; ++index) {
                std::array<uint8_t, 16> server{};
                std::memcpy(server.data(), frame + option_offset + 8 + index * 16u, 16);
                rdnss.servers.push_back(server);
            }
            ra.rdnss.push_back(std::move(rdnss));
        }

        option_offset += option_length;
    }
}

void parse_redirect(FrameReport& report, const uint8_t* frame) {
    const size_t offset = report.icmp_offset;
    const size_t length = report.icmp_length;

    report.redirect.emplace();
    RedirectInfo& redirect = *report.redirect;
    redirect.stored_checksum = report.icmp_checksum;
    redirect.computed_checksum =
        compute_icmpv6_checksum(report.ip_src, report.ip_dst, frame + offset, length);
    redirect.checksum_valid = (redirect.computed_checksum == redirect.stored_checksum);
    std::memcpy(redirect.target.data(), frame + offset + 8, 16);
    std::memcpy(redirect.destination.data(), frame + offset + 24, 16);

    if (!walk_icmp_options(frame, offset + 40, offset + length, report)) {
        return;
    }
}

void parse_dhcpv6(FrameReport& report, const uint8_t* payload, size_t length) {
    Dhcpv6Info dhcp;
    dhcp.message_type = payload[0];
    std::memcpy(dhcp.transaction_id.data(), payload + 1, 3);

    size_t option_offset = 4;
    while (option_offset + 4 <= length) {
        uint16_t option_code = read_be16(payload + option_offset);
        uint16_t option_length = read_be16(payload + option_offset + 2);
        size_t data_start = option_offset + 4;
        if (option_length > length - data_start) {
            mark_malformed(report, Reason::DhcpMessageMalformed,
                           "DHCPv6 option length overruns message");
            return;
        }
        DhcpOptionInfo option;
        option.code = option_code;
        option.data.assign(payload + data_start, payload + data_start + option_length);
        dhcp.options.push_back(std::move(option));
        option_offset = data_start + static_cast<size_t>(option_length);
    }
    if (option_offset != length) {
        mark_malformed(report, Reason::DhcpMessageMalformed,
                       "DHCPv6 message has trailing bytes after options");
        return;
    }
    report.dhcpv6.emplace(std::move(dhcp));
}

Decision make_decision(Action action, Reason reason, std::string detail, FrameReport report) {
    Decision decision;
    decision.action = action;
    decision.reason = reason;
    decision.detail = std::move(detail);
    decision.frame = std::move(report);
    return decision;
}

}  // namespace

const char* reason_name(Reason reason) noexcept {
    switch (reason) {
        case Reason::Permitted:
            return "PERMITTED";
        case Reason::NotIpv6:
            return "NOT_IPV6";
        case Reason::MalformedFrame:
            return "MALFORMED_FRAME";
        case Reason::FragmentHeaderPresent:
            return "FRAGMENT_HEADER_PRESENT";
        case Reason::ExtensionChainTooDeep:
            return "EXTENSION_CHAIN_TOO_DEEP";
        case Reason::RaFromUntrustedPort:
            return "RA_FROM_UNTRUSTED_PORT";
        case Reason::RedirectFromUntrustedPort:
            return "REDIRECT_FROM_UNTRUSTED_PORT";
        case Reason::IcmpHopLimitInvalid:
            return "ICMP_HOP_LIMIT_INVALID";
        case Reason::IcmpSourceNotLinkLocal:
            return "ICMP_SOURCE_NOT_LINK_LOCAL";
        case Reason::IcmpChecksumInvalid:
            return "ICMP_CHECKSUM_INVALID";
        case Reason::VlanPolicyMissing:
            return "VLAN_POLICY_MISSING";
        case Reason::RaPrefixNotWhitelisted:
            return "RA_PREFIX_NOT_WHITELISTED";
        case Reason::RaRdnssNotAuthorized:
            return "RA_RDNSS_NOT_AUTHORIZED";
        case Reason::DhcpServerMessageFromUntrustedPort:
            return "DHCP_SERVER_MESSAGE_FROM_UNTRUSTED_PORT";
        case Reason::DhcpServerIdMissing:
            return "DHCP_SERVER_ID_MISSING";
        case Reason::DhcpServerIdMismatch:
            return "DHCP_SERVER_ID_MISMATCH";
        case Reason::DhcpMessageMalformed:
            return "DHCP_MESSAGE_MALFORMED";
        case Reason::DhcpPortDirectionInvalid:
            return "DHCP_PORT_DIRECTION_INVALID";
    }
    return "UNKNOWN_REASON";
}

bool Prefix6::contains(const std::array<uint8_t, 16>& candidate,
                       uint8_t candidate_length) const noexcept {
    if (length > 128 || candidate_length > 128 || candidate_length < length) {
        return false;
    }
    uint8_t full_bytes = static_cast<uint8_t>(length / 8u);
    uint8_t remaining_bits = static_cast<uint8_t>(length % 8u);
    for (uint8_t index = 0; index < full_bytes; ++index) {
        if (addr[index] != candidate[index]) {
            return false;
        }
    }
    if (remaining_bits != 0) {
        uint8_t mask = static_cast<uint8_t>(0xFFu << (8u - remaining_bits));
        if (static_cast<uint8_t>(addr[full_bytes] & mask) !=
            static_cast<uint8_t>(candidate[full_bytes] & mask)) {
            return false;
        }
    }
    return true;
}

const VlanPolicy* GuardPolicy::find_vlan(uint16_t vlan_id) const noexcept {
    for (const VlanPolicy& policy : vlans) {
        if (policy.vlan_id == vlan_id) {
            return &policy;
        }
    }
    return nullptr;
}

bool GuardPolicy::prefix_authorized(const std::array<uint8_t, 16>& prefix,
                                     uint8_t prefix_length, uint16_t vlan_id) const {
    const VlanPolicy* policy = find_vlan(vlan_id);
    if (policy == nullptr) {
        return false;
    }
    for (const Prefix6& allowed : policy->ra_prefix_whitelist) {
        if (allowed.contains(prefix, prefix_length)) {
            return true;
        }
    }
    return false;
}

bool GuardPolicy::rdnss_authorized(const std::array<uint8_t, 16>& dns_server,
                                   uint16_t vlan_id) const {
    const VlanPolicy* policy = find_vlan(vlan_id);
    if (policy == nullptr) {
        return false;
    }
    for (const std::array<uint8_t, 16>& allowed : policy->authorized_rdnss) {
        if (allowed == dns_server) {
            return true;
        }
    }
    return false;
}

bool GuardPolicy::server_duid_authorized(const std::vector<uint8_t>& duid,
                                          uint16_t vlan_id) const {
    const VlanPolicy* policy = find_vlan(vlan_id);
    if (policy == nullptr) {
        return false;
    }
    for (const std::vector<uint8_t>& allowed : policy->authorized_server_duids) {
        if (allowed == duid) {
            return true;
        }
    }
    return false;
}

const DhcpOptionInfo* Dhcpv6Info::find_option(uint16_t code) const {
    for (const DhcpOptionInfo& option : options) {
        if (option.code == code) {
            return &option;
        }
    }
    return nullptr;
}

uint16_t compute_icmpv6_checksum(const std::array<uint8_t, 16>& source,
                                 const std::array<uint8_t, 16>& destination,
                                 const uint8_t* message, size_t message_length) {
    uint8_t pseudo_header[40];
    std::memcpy(pseudo_header, source.data(), 16);
    std::memcpy(pseudo_header + 16, destination.data(), 16);
    uint32_t upper_length = static_cast<uint32_t>(message_length);
    pseudo_header[32] = static_cast<uint8_t>((upper_length >> 24) & 0xFFu);
    pseudo_header[33] = static_cast<uint8_t>((upper_length >> 16) & 0xFFu);
    pseudo_header[34] = static_cast<uint8_t>((upper_length >> 8) & 0xFFu);
    pseudo_header[35] = static_cast<uint8_t>(upper_length & 0xFFu);
    pseudo_header[36] = 0;
    pseudo_header[37] = 0;
    pseudo_header[38] = 0;
    pseudo_header[39] = kProtoIcmpv6;

    ChecksumAccumulator accumulator;
    accumulator.add_bytes(pseudo_header, sizeof(pseudo_header));
    accumulator.add_bytes(message, 2);
    if (message_length > 4) {
        accumulator.add_bytes(message + 4, message_length - 4);
    }
    return accumulator.finish();
}

bool is_link_local_ipv6(const std::array<uint8_t, 16>& address) noexcept {
    return address[0] == 0xFE && static_cast<uint8_t>(address[1] & 0xC0u) == 0x80u;
}

std::string format_ipv6(const std::array<uint8_t, 16>& address) {
    char buffer[64];
    int written = std::snprintf(
        buffer, sizeof(buffer),
        "%02x%02x:%02x%02x:%02x%02x:%02x%02x:%02x%02x:%02x%02x:%02x%02x:%02x%02x",
        address[0], address[1], address[2], address[3], address[4], address[5], address[6],
        address[7], address[8], address[9], address[10], address[11], address[12],
        address[13], address[14], address[15]);
    if (written < 0) {
        return "<invalid-ipv6>";
    }
    return std::string(buffer, static_cast<size_t>(written));
}

std::string format_prefix6(const std::array<uint8_t, 16>& address, uint8_t prefix_length) {
    return format_ipv6(address) + "/" + std::to_string(prefix_length);
}

std::vector<uint8_t> hex_decode(std::string_view text) {
    std::vector<uint8_t> result;
    int high_nibble = -1;
    for (char raw : text) {
        unsigned char character = static_cast<unsigned char>(raw);
        int nibble = -1;
        if (character >= '0' && character <= '9') {
            nibble = static_cast<int>(character - '0');
        } else if (character >= 'a' && character <= 'f') {
            nibble = static_cast<int>(character - 'a' + 10);
        } else if (character >= 'A' && character <= 'F') {
            nibble = static_cast<int>(character - 'A' + 10);
        }
        if (nibble < 0) {
            continue;
        }
        if (high_nibble < 0) {
            high_nibble = nibble;
        } else {
            result.push_back(static_cast<uint8_t>((high_nibble << 4) | nibble));
            high_nibble = -1;
        }
    }
    return result;
}

std::string hex_encode(const uint8_t* data, size_t length) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(length * 2u);
    for (size_t index = 0; index < length; ++index) {
        result[index * 2u] = digits[(data[index] >> 4) & 0x0Fu];
        result[index * 2u + 1u] = digits[data[index] & 0x0Fu];
    }
    return result;
}

namespace {

int hex_nibble_value(char character) noexcept {
    unsigned char value = static_cast<unsigned char>(character);
    if (value >= '0' && value <= '9') {
        return static_cast<int>(value - '0');
    }
    if (value >= 'a' && value <= 'f') {
        return static_cast<int>(value - 'a' + 10);
    }
    if (value >= 'A' && value <= 'F') {
        return static_cast<int>(value - 'A' + 10);
    }
    return -1;
}

bool parse_ipv6_groups(std::string_view part, std::array<uint16_t, 8>& groups,
                        size_t& group_count) noexcept {
    group_count = 0;
    size_t start = 0;
    while (start <= part.size()) {
        size_t colon = part.find(':', start);
        std::string_view token =
            part.substr(start, colon == std::string_view::npos ? std::string_view::npos
                                                               : colon - start);
        if (token.empty()) {
            return false;
        }
        if (token.size() > 4) {
            return false;
        }
        uint32_t value = 0;
        for (char character : token) {
            int nibble = hex_nibble_value(character);
            if (nibble < 0) {
                return false;
            }
            value = (value << 4) | static_cast<uint32_t>(nibble);
        }
        if (value > 0xFFFFu || group_count >= groups.size()) {
            return false;
        }
        groups[group_count] = static_cast<uint16_t>(value);
        ++group_count;
        if (colon == std::string_view::npos) {
            break;
        }
        start = colon + 1;
    }
    return true;
}

}  // namespace

bool parse_ipv6_address(std::string_view text, std::array<uint8_t, 16>& address) noexcept {
    address.fill(0);
    std::array<uint16_t, 8> groups{};
    size_t group_count = 0;

    size_t double_colon = text.find("::");
    if (double_colon == std::string_view::npos) {
        if (!parse_ipv6_groups(text, groups, group_count) || group_count != 8) {
            return false;
        }
    } else {
        std::array<uint16_t, 8> left_groups{};
        std::array<uint16_t, 8> right_groups{};
        size_t left_count = 0;
        size_t right_count = 0;
        std::string_view left_part = text.substr(0, double_colon);
        std::string_view right_part = text.substr(double_colon + 2);
        if (!left_part.empty() &&
            (!parse_ipv6_groups(left_part, left_groups, left_count) || left_count > 7)) {
            return false;
        }
        if (!right_part.empty() &&
            (!parse_ipv6_groups(right_part, right_groups, right_count) || right_count > 7)) {
            return false;
        }
        if (left_count + right_count > 7) {
            return false;
        }
        size_t fill_count = 8 - left_count - right_count;
        size_t cursor = 0;
        for (size_t index = 0; index < left_count; ++index) {
            groups[cursor++] = left_groups[index];
        }
        cursor += fill_count;
        for (size_t index = 0; index < right_count; ++index) {
            groups[cursor++] = right_groups[index];
        }
        group_count = 8;
    }

    for (size_t index = 0; index < 8; ++index) {
        address[index * 2u] = static_cast<uint8_t>((groups[index] >> 8) & 0xFFu);
        address[index * 2u + 1u] = static_cast<uint8_t>(groups[index] & 0xFFu);
    }
    return group_count == 8;
}

FrameReport parse_frame(FrameView frame) {
    FrameReport report;
    const uint8_t* p = frame.bytes;
    const size_t n = frame.length;

    if (p == nullptr || n < 14) {
        mark_malformed(report, Reason::MalformedFrame,
                       "frame shorter than the 14-byte Ethernet header");
        return report;
    }

    report.ethernet_present = true;
    std::memcpy(report.dst_mac.data(), p, 6);
    std::memcpy(report.src_mac.data(), p + 6, 6);

    size_t offset = 12;
    uint16_t ethertype = read_be16(p + offset);
    offset += 2;

    unsigned tag_count = 0;
    while (ethertype == kEtherTypeVlan || ethertype == kEtherTypeQinQ ||
           ethertype == kEtherTypeVlanLegacy1 || ethertype == kEtherTypeVlanLegacy2) {
        if (!range_within(offset, 4, n)) {
            mark_malformed(report, Reason::MalformedFrame, "truncated 802.1Q VLAN tag");
            return report;
        }
        VlanTagInfo tag;
        tag.tpid = ethertype;
        tag.tci = read_be16(p + offset);
        tag.vid = static_cast<uint16_t>(tag.tci & 0x0FFFu);
        report.vlan_tags.push_back(tag);
        ethertype = read_be16(p + offset + 2);
        offset += 4;
        ++tag_count;
        if (tag_count > 8) {
            mark_malformed(report, Reason::MalformedFrame, "more than 8 nested VLAN tags");
            return report;
        }
    }
    report.ethertype = ethertype;
    report.effective_vlan = report.vlan_tags.empty() ? 0 : report.vlan_tags.back().vid;

    if (ethertype != kEtherTypeIpv6) {
        report.is_ipv6 = false;
        report.well_formed = true;
        report.parse_reason = Reason::NotIpv6;
        return report;
    }
    report.is_ipv6 = true;

    if (!range_within(offset, 40, n)) {
        mark_malformed(report, Reason::MalformedFrame, "truncated 40-byte IPv6 fixed header");
        return report;
    }

    uint8_t version = static_cast<uint8_t>(p[offset] >> 4);
    if (version != 6) {
        mark_malformed(report, Reason::MalformedFrame, "IPv6 version field is not 6");
        return report;
    }

    report.ip_version = 6;
    report.traffic_class =
        static_cast<uint8_t>((static_cast<uint16_t>(p[offset] & 0x0Fu) << 4) |
                             static_cast<uint16_t>(p[offset + 1] >> 4));
    report.flow_label =
        (static_cast<uint32_t>(p[offset + 1] & 0x0Fu) << 16) |
        (static_cast<uint32_t>(p[offset + 2]) << 8) | static_cast<uint32_t>(p[offset + 3]);
    report.ipv6_payload_length = read_be16(p + offset + 4);
    report.first_next_header = p[offset + 6];
    report.hop_limit = p[offset + 7];
    std::memcpy(report.ip_src.data(), p + offset + 8, 16);
    std::memcpy(report.ip_dst.data(), p + offset + 24, 16);
    report.ipv6_header_offset = offset;

    size_t ipv6_header_end = offset + 40;
    size_t payload_end;
    if (report.ipv6_payload_length == 0) {
        payload_end = n;
    } else {
        size_t declared_end = ipv6_header_end + static_cast<size_t>(report.ipv6_payload_length);
        if (declared_end > n) {
            mark_malformed(report, Reason::MalformedFrame,
                           "IPv6 payload length extends beyond the captured frame");
            return report;
        }
        payload_end = declared_end;
    }
    report.ipv6_payload_end = payload_end;

    size_t chain_offset = ipv6_header_end;
    uint8_t next_header = report.first_next_header;

    while (next_header == kProtoHopByHop || next_header == kProtoRouting ||
           next_header == kProtoFragment || next_header == kProtoAh ||
           next_header == kProtoDestOptions) {
        size_t header_length = 0;
        if (next_header == kProtoFragment) {
            header_length = 8;
        } else if (next_header == kProtoAh) {
            if (!range_within(chain_offset, 2, payload_end)) {
                mark_malformed(report, Reason::MalformedFrame, "truncated AH header");
                return report;
            }
            uint8_t length_field = p[chain_offset + 1];
            header_length = static_cast<size_t>(static_cast<uint32_t>(length_field) + 2u) * 4u;
        } else {
            if (!range_within(chain_offset, 2, payload_end)) {
                mark_malformed(report, Reason::MalformedFrame, "truncated IPv6 extension header");
                return report;
            }
            uint8_t length_field = p[chain_offset + 1];
            header_length = static_cast<size_t>(static_cast<uint32_t>(length_field) + 1u) * 8u;
        }

        if (header_length < 8 || !range_within(chain_offset, header_length, payload_end)) {
            mark_malformed(report, Reason::MalformedFrame,
                           "IPv6 extension header length overruns the IPv6 payload");
            return report;
        }

        ExtensionHeaderInfo header_info;
        header_info.type = next_header;
        header_info.offset = chain_offset;
        header_info.length = header_length;
        report.extension_headers.push_back(header_info);

        if (next_header == kProtoFragment) {
            report.has_fragment_header = true;
            uint16_t fragment_field = read_be16(p + chain_offset + 2);
            report.fragment_offset =
                static_cast<uint16_t>((fragment_field >> 3) & 0x1FFFu);
            report.fragment_more = (fragment_field & 0x0001u) != 0;
            report.fragment_is_atomic = (report.fragment_offset == 0 && !report.fragment_more);
            report.fragment_identification = read_be32(p + chain_offset + 4);
        }

        next_header = p[chain_offset];
        chain_offset += header_length;
    }

    report.final_next_header = next_header;
    report.upper_layer_offset = chain_offset;

    bool upper_layer_complete =
        !report.has_fragment_header ||
        (report.fragment_offset == 0 && !report.fragment_more);

    if (upper_layer_complete) {
        if (next_header == kProtoIcmpv6) {
            if (!range_within(chain_offset, 4, payload_end)) {
                mark_malformed(report, Reason::MalformedFrame, "truncated ICMPv6 header");
                return report;
            }
            report.is_icmpv6 = true;
            report.icmp_offset = chain_offset;
            report.icmp_type = p[chain_offset];
            report.icmp_code = p[chain_offset + 1];
            report.icmp_checksum = read_be16(p + chain_offset + 2);
            report.icmp_length = payload_end - chain_offset;

            if (report.icmp_type == kIcmp6RouterAdvertisement) {
                if (report.icmp_length < 16) {
                    mark_malformed(report, Reason::MalformedFrame,
                                   "Router Advertisement shorter than its 16-byte fixed part");
                    return report;
                }
                parse_router_advertisement(report, p);
                if (!report.well_formed && report.parse_reason != Reason::Permitted) {
                    return report;
                }
            } else if (report.icmp_type == kIcmp6Redirect) {
                if (report.icmp_length < 40) {
                    mark_malformed(report, Reason::MalformedFrame,
                                   "Redirect shorter than its 40-byte fixed part");
                    return report;
                }
                parse_redirect(report, p);
                if (!report.well_formed && report.parse_reason != Reason::Permitted) {
                    return report;
                }
            }
        } else if (next_header == kProtoUdp) {
            if (!range_within(chain_offset, 8, payload_end)) {
                mark_malformed(report, Reason::MalformedFrame, "truncated UDP header");
                return report;
            }
            report.is_udp = true;
            report.udp_offset = chain_offset;
            report.udp_source_port = read_be16(p + chain_offset);
            report.udp_destination_port = read_be16(p + chain_offset + 2);
            report.udp_length = read_be16(p + chain_offset + 4);

            if (report.udp_length < 8) {
                mark_malformed(report, Reason::MalformedFrame, "UDP length field smaller than 8");
                return report;
            }
            if (!range_within(chain_offset, report.udp_length, payload_end)) {
                mark_malformed(report, Reason::MalformedFrame,
                               "UDP length overruns the IPv6 payload");
                return report;
            }

            bool dhcp_ports =
                report.udp_source_port == kDhcp6ClientPort ||
                report.udp_source_port == kDhcp6ServerPort ||
                report.udp_destination_port == kDhcp6ClientPort ||
                report.udp_destination_port == kDhcp6ServerPort;
            size_t dhcp_offset = chain_offset + 8;
            size_t dhcp_length = static_cast<size_t>(report.udp_length) - 8u;
            if (dhcp_ports && dhcp_length >= 4) {
                parse_dhcpv6(report, p + dhcp_offset, dhcp_length);
                if (!report.well_formed && report.parse_reason != Reason::Permitted) {
                    return report;
                }
            }
        }
    }

    report.well_formed = true;
    if (report.parse_reason == Reason::Permitted) {
        report.parse_reason = Reason::Permitted;
    }
    return report;
}

Decision inspect_frame(FrameView frame, const PortContext& port, const GuardPolicy& policy) {
    FrameReport report = parse_frame(frame);

    if (!report.ethernet_present) {
        return make_decision(Action::Deny, Reason::MalformedFrame,
                             "missing Ethernet frame header", std::move(report));
    }
    if (!report.is_ipv6) {
        return make_decision(Action::Permit, Reason::NotIpv6,
                             "non-IPv6 ethertype 0x" +
                                 hex_encode(reinterpret_cast<const uint8_t*>(&report.ethertype), 2) +
                                 " is outside the IPv6 control-plane guard scope",
                             std::move(report));
    }
    if (!report.well_formed) {
        Reason reason = report.parse_reason;
        if (reason == Reason::Permitted) {
            reason = Reason::MalformedFrame;
        }
        return make_decision(Action::Deny, reason, report.parse_detail, std::move(report));
    }

    if (policy.drop_fragment_headers && report.has_fragment_header) {
        std::ostringstream detail;
        detail << "IPv6 Fragment Header present (offset=" << report.fragment_offset
               << ", M=" << (report.fragment_more ? 1 : 0)
               << "); fragmented control plane is rejected by the RFC 7113 hard policy";
        return make_decision(Action::Deny, Reason::FragmentHeaderPresent, detail.str(),
                             std::move(report));
    }

    if (report.extension_headers.size() > policy.max_extension_headers) {
        std::ostringstream detail;
        detail << "extension header chain depth " << report.extension_headers.size()
               << " exceeds policy limit " << policy.max_extension_headers;
        return make_decision(Action::Deny, Reason::ExtensionChainTooDeep, detail.str(),
                             std::move(report));
    }

    const VlanPolicy* vlan_policy = policy.find_vlan(report.effective_vlan);

    if (report.is_icmpv6 && report.icmp_type == kIcmp6RouterAdvertisement) {
        if (!port_has_trust(port.trust, PortTrust::RouterTrusted)) {
            return make_decision(
                Action::Deny, Reason::RaFromUntrustedPort,
                "ICMPv6 Router Advertisement (type 134) ingress on non-router-trusted port " +
                    std::to_string(port.port_id),
                std::move(report));
        }
        if (report.hop_limit != kRouterAdvertisementHopLimit) {
            return make_decision(Action::Deny, Reason::IcmpHopLimitInvalid,
                                 "RA IPv6 Hop Limit " + std::to_string(report.hop_limit) +
                                     " is not 255 (RFC 4861)",
                                 std::move(report));
        }
        if (!is_link_local_ipv6(report.ip_src)) {
            return make_decision(Action::Deny, Reason::IcmpSourceNotLinkLocal,
                                 "RA source address " + format_ipv6(report.ip_src) +
                                     " is not in fe80::/10 link-local range",
                                 std::move(report));
        }
        if (!report.ra.has_value() || !report.ra->checksum_valid) {
            return make_decision(Action::Deny, Reason::IcmpChecksumInvalid,
                                 "ICMPv6 checksum verification failed for Router Advertisement",
                                 std::move(report));
        }
        if (vlan_policy == nullptr) {
            return make_decision(Action::Deny, Reason::VlanPolicyMissing,
                                 "no RA prefix whitelist configured for effective VLAN " +
                                     std::to_string(report.effective_vlan),
                                 std::move(report));
        }
        for (const PrefixOptionInfo& prefix_option : report.ra->prefixes) {
            if (!policy.prefix_authorized(prefix_option.prefix, prefix_option.prefix_length,
                                           report.effective_vlan)) {
                return make_decision(
                    Action::Deny, Reason::RaPrefixNotWhitelisted,
                    "Prefix Information option " +
                        format_prefix6(prefix_option.prefix, prefix_option.prefix_length) +
                        " is not contained in the authorized prefix whitelist of VLAN " +
                        std::to_string(report.effective_vlan),
                    std::move(report));
            }
        }
        for (const RdnssOptionInfo& rdnss : report.ra->rdnss) {
            for (const std::array<uint8_t, 16>& server : rdnss.servers) {
                if (!policy.rdnss_authorized(server, report.effective_vlan)) {
                    return make_decision(
                        Action::Deny, Reason::RaRdnssNotAuthorized,
                        "RDNSS DNS server " + format_ipv6(server) +
                            " is not authorized for VLAN " +
                            std::to_string(report.effective_vlan),
                        std::move(report));
                }
            }
        }
        return make_decision(Action::Permit, Reason::Permitted,
                             "authorized Router Advertisement passed RA Guard policy",
                             std::move(report));
    }

    if (report.is_icmpv6 && report.icmp_type == kIcmp6Redirect) {
        if (!port_has_trust(port.trust, PortTrust::RouterTrusted)) {
            return make_decision(
                Action::Deny, Reason::RedirectFromUntrustedPort,
                "ICMPv6 Redirect (type 137) ingress on non-router-trusted port " +
                    std::to_string(port.port_id),
                std::move(report));
        }
        if (report.hop_limit != kRouterAdvertisementHopLimit) {
            return make_decision(Action::Deny, Reason::IcmpHopLimitInvalid,
                                 "Redirect IPv6 Hop Limit " + std::to_string(report.hop_limit) +
                                     " is not 255 (RFC 4861)",
                                 std::move(report));
        }
        if (!is_link_local_ipv6(report.ip_src)) {
            return make_decision(Action::Deny, Reason::IcmpSourceNotLinkLocal,
                                 "Redirect source address " + format_ipv6(report.ip_src) +
                                     " is not in fe80::/10 link-local range",
                                 std::move(report));
        }
        if (!report.redirect.has_value() || !report.redirect->checksum_valid) {
            return make_decision(Action::Deny, Reason::IcmpChecksumInvalid,
                                 "ICMPv6 checksum verification failed for Redirect",
                                 std::move(report));
        }
        return make_decision(Action::Permit, Reason::Permitted,
                             "authorized Redirect passed RA Guard policy", std::move(report));
    }

    if (report.dhcpv6.has_value()) {
        const Dhcpv6Info& dhcp = *report.dhcpv6;
        bool is_server_response =
            dhcp.message_type == kDhcp6MessageAdvertise ||
            dhcp.message_type == kDhcp6MessageReply ||
            dhcp.message_type == kDhcp6MessageReconfigure;

        if (is_server_response) {
            if (report.udp_source_port != kDhcp6ServerPort ||
                report.udp_destination_port != kDhcp6ClientPort) {
                return make_decision(
                    Action::Deny, Reason::DhcpPortDirectionInvalid,
                    "DHCPv6 server response must use UDP source 547 and destination 546",
                    std::move(report));
            }
            if (!port_has_trust(port.trust, PortTrust::DhcpServerTrusted)) {
                return make_decision(
                    Action::Deny, Reason::DhcpServerMessageFromUntrustedPort,
                    "DHCPv6 server message type " + std::to_string(dhcp.message_type) +
                        " ingress on port " + std::to_string(port.port_id) +
                        " without the authorized DHCPv6-server trust role (RFC 7610 shield)",
                    std::move(report));
            }
            if (vlan_policy == nullptr) {
                return make_decision(Action::Deny, Reason::VlanPolicyMissing,
                                     "no DHCPv6 server DUID policy configured for VLAN " +
                                         std::to_string(report.effective_vlan),
                                     std::move(report));
            }
            const DhcpOptionInfo* server_id = dhcp.find_option(kDhcp6OptionServerId);
            if (server_id == nullptr) {
                return make_decision(Action::Deny, Reason::DhcpServerIdMissing,
                                     "DHCPv6 server response lacks Server Identifier option (code 2)",
                                     std::move(report));
            }
            if (!policy.server_duid_authorized(server_id->data, report.effective_vlan)) {
                return make_decision(
                    Action::Deny, Reason::DhcpServerIdMismatch,
                    "Server Identifier DUID " + hex_encode(server_id->data.data(),
                                                            server_id->data.size()) +
                        " does not exactly match the authorized server DUID for VLAN " +
                        std::to_string(report.effective_vlan),
                    std::move(report));
            }
            return make_decision(Action::Permit, Reason::Permitted,
                                 "authorized DHCPv6 server response passed DHCPv6 Shield",
                                 std::move(report));
        }
    }

    return make_decision(Action::Permit, Reason::Permitted,
                         "frame is not a governed RA/Redirect/DHCPv6-server control message",
                         std::move(report));
}

Decision inspect_frame(const std::vector<uint8_t>& frame, const PortContext& port,
                      const GuardPolicy& policy) {
    FrameView view{frame.data(), frame.size()};
    return inspect_frame(view, port, policy);
}

Decision inspect_frame(const uint8_t* data, size_t length, const PortContext& port,
                      const GuardPolicy& policy) {
    return inspect_frame(FrameView{data, length}, port, policy);
}

}  // namespace guard
}  // namespace vswitch
