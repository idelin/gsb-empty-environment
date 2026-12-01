#ifndef SCTP_FW_SCTP_FIREWALL_H
#define SCTP_FW_SCTP_FIREWALL_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace sctp_fw {

enum class IpVersion : std::uint8_t { v4 = 4, v6 = 6 };

struct IpAddress {
    IpVersion version = IpVersion::v4;
    std::array<std::uint8_t, 16> bytes{};

    static IpAddress ipv4(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) noexcept;
    static IpAddress ipv6(const std::array<std::uint8_t, 16>& address) noexcept;
    static std::optional<IpAddress> parse(const std::string& text) noexcept;

    bool is_v4() const noexcept { return version == IpVersion::v4; }
    bool is_v6() const noexcept { return version == IpVersion::v6; }
    std::string to_string() const;
};

bool operator==(const IpAddress& left, const IpAddress& right) noexcept;
bool operator!=(const IpAddress& left, const IpAddress& right) noexcept;
bool operator<(const IpAddress& left, const IpAddress& right) noexcept;

struct PacketContext {
    IpAddress source_ip;
    IpAddress destination_ip;
};

struct SctpHeader {
    std::uint16_t source_port = 0;
    std::uint16_t destination_port = 0;
    std::uint32_t verification_tag = 0;
    std::uint32_t checksum = 0;
};

struct Parameter {
    std::uint16_t type = 0;
    std::uint16_t length = 0;
    std::size_t offset = 0;
    std::vector<Parameter> nested;
};

struct AddressClaim {
    IpAddress address;
    std::size_t offset = 0;
};

struct SctpChunk {
    std::uint8_t type = 0;
    std::uint8_t flags = 0;
    std::uint16_t length = 0;
    std::size_t offset = 0;
    std::size_t value_offset = 0;
    std::size_t value_length = 0;
    std::vector<Parameter> parameters;
    std::vector<AddressClaim> address_claims;
};

struct ParsedSctpPacket {
    SctpHeader header;
    std::vector<SctpChunk> chunks;
};

enum class ErrorCode {
    none = 0,
    invalid_argument,
    invalid_configuration,
    packet_too_short,
    packet_too_large,
    checksum_mismatch,
    chunk_header_truncated,
    chunk_length_too_small,
    chunk_length_beyond_packet,
    missing_chunk_padding,
    malformed_parameter,
    malformed_init,
    init_not_alone,
    init_verification_tag_nonzero,
    init_zero_tag,
    init_window_too_small,
    init_zero_streams,
    init_ack_malformed,
    malformed_cookie,
    cookie_bad_mac,
    cookie_expired,
    cookie_future_timestamp,
    cookie_binding_mismatch,
    cookie_verification_tag_mismatch,
    forbidden_multihoming_address,
    unauthorized_multihoming_address,
    unauthenticated_asconf,
    invalid_sctp_auth,
    association_not_found,
    verification_tag_mismatch,
    unexpected_chunk,
    duplicate_auth_chunk
};

const char* to_string(ErrorCode code) noexcept;

struct ParseResult {
    ErrorCode error = ErrorCode::none;
    std::size_t error_offset = 0;
    ParsedSctpPacket packet;
    bool checksum_valid = false;

    bool ok() const noexcept { return error == ErrorCode::none; }
};

// Strictly parses the 12-byte common header and the complete, 4-byte-aligned
// chunk list. Malformed parameters in INIT, INIT ACK and ASCONF chunks are
// also rejected. A valid SCTP checksum is required by default.
ParseResult parse_sctp_packet(const std::uint8_t* data, std::size_t length,
                              bool verify_checksum = true);
ParseResult parse_sctp_packet(const std::vector<std::uint8_t>& packet,
                              bool verify_checksum = true);

struct FirewallConfig {
    // At least 16 bytes are required; 32 bytes are recommended.
    std::vector<std::uint8_t> cookie_key;
    // Shared SCTP-AUTH key used to authenticate ASCONF chunks.
    std::vector<std::uint8_t> sctp_auth_key;
    std::uint16_t sctp_auth_key_id = 1;
    // Maximum age of a handshake cookie in seconds. Zero expires immediately.
    std::uint64_t cookie_lifetime_seconds = 30;
    std::uint32_t advertised_receiver_window = 65535;
    std::uint16_t outbound_streams = 32;
    std::uint16_t inbound_streams = 32;
    // Public addresses that a peer may add through INIT / INIT ACK / ASCONF.
    // The actual source address is always accepted as the primary address.
    std::vector<IpAddress> authorized_multihoming_addresses;
    // Local addresses advertised in locally generated INIT ACK packets.
    std::vector<IpAddress> local_addresses;
};

struct InspectionResult {
    bool accepted = false;
    ErrorCode error = ErrorCode::none;
    std::size_t chunk_index = 0;

    explicit operator bool() const noexcept { return accepted; }
};

struct InitAckResponse {
    std::vector<std::uint8_t> packet;
    std::vector<std::uint8_t> cookie;
    std::uint32_t initiate_tag = 0;
};

struct InitAckBuildResult {
    bool ok = false;
    ErrorCode error = ErrorCode::none;
    InitAckResponse response;

    explicit operator bool() const noexcept { return ok; }
};

struct AssociationKey {
    IpAddress peer_ip;
    IpAddress local_ip;
    std::uint16_t peer_port = 0;
    std::uint16_t local_port = 0;
};

struct AssociationView {
    std::uint32_t inbound_verification_tag = 0;
    std::uint32_t outbound_verification_tag = 0;
};

class SctpFirewall {
public:
    explicit SctpFirewall(FirewallConfig config);

    // Packets received from the external peer toward the protected core.
    InspectionResult inspect_inbound(const std::uint8_t* data, std::size_t length,
                                     const PacketContext& context,
                                     std::uint64_t now_epoch_seconds) const;
    InspectionResult inspect_inbound(const std::vector<std::uint8_t>& packet,
                                     const PacketContext& context,
                                     std::uint64_t now_epoch_seconds) const;

    // Packets emitted by the protected core toward the external peer. This
    // validates locally generated INIT ACK / COOKIE ACK messages as well as
    // established DATA/SACK/ABORT/SHUTDOWN traffic.
    InspectionResult inspect_outbound(const std::uint8_t* data, std::size_t length,
                                      const PacketContext& context,
                                      std::uint64_t now_epoch_seconds) const;
    InspectionResult inspect_outbound(const std::vector<std::uint8_t>& packet,
                                      const PacketContext& context,
                                      std::uint64_t now_epoch_seconds) const;

    // Validates an inbound INIT and creates a checksummed INIT ACK containing a
    // bound HMAC-SHA256 state cookie. No per-association state is allocated.
    InitAckBuildResult build_init_ack(const std::uint8_t* data, std::size_t length,
                                      const PacketContext& context,
                                      std::uint64_t now_epoch_seconds) const;
    InitAckBuildResult build_init_ack(const std::vector<std::uint8_t>& packet,
                                      const PacketContext& context,
                                      std::uint64_t now_epoch_seconds) const;

    std::optional<AssociationView> association(
        const IpAddress& peer_ip, const IpAddress& local_ip,
        std::uint16_t peer_port, std::uint16_t local_port) const;

    const FirewallConfig& config() const noexcept { return config_; }

private:
    InspectionResult inspect(const std::uint8_t* data, std::size_t length,
                             const PacketContext& context, bool inbound,
                             std::uint64_t now_epoch_seconds) const;

    FirewallConfig config_;
    mutable std::mutex mutex_;
    mutable std::map<AssociationKey, AssociationView> associations_;
};

}  // namespace sctp_fw

#endif
