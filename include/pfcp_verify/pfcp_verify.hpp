#ifndef PFCP_VERIFY_PFCP_VERIFY_HPP
#define PFCP_VERIFY_PFCP_VERIFY_HPP

#include <cstddef>
#include <cstdint>
#include <array>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace pfcp_verify {

constexpr uint8_t kPfcpVersion = 1;
constexpr uint16_t kFlagVersionMask = 0xE0U;
constexpr uint16_t kFlagSpareMask = 0x1CU;
constexpr uint8_t kFlagMp = 0x02U;
constexpr uint8_t kFlagS = 0x01U;
constexpr uint32_t kSequenceMask = 0x00FFFFFFU;
constexpr uint32_t kSequenceModulus = 0x01000000U;
constexpr uint32_t kHardMaxIeDepth = 32U;

constexpr uint8_t kMessageHeartbeatRequest = 1;
constexpr uint8_t kMessageHeartbeatResponse = 2;
constexpr uint8_t kMessageAssociationSetupRequest = 5;
constexpr uint8_t kMessageAssociationSetupResponse = 6;
constexpr uint8_t kMessageAssociationReleaseRequest = 9;
constexpr uint8_t kMessageAssociationReleaseResponse = 10;
constexpr uint8_t kMessageVersionReportRequest = 11;
constexpr uint8_t kMessageVersionReportResponse = 12;
constexpr uint8_t kMessageSessionEstablishmentRequest = 50;
constexpr uint8_t kMessageSessionEstablishmentResponse = 51;
constexpr uint8_t kMessageSessionModificationRequest = 52;
constexpr uint8_t kMessageSessionModificationResponse = 53;
constexpr uint8_t kMessageSessionDeletionRequest = 54;
constexpr uint8_t kMessageSessionDeletionResponse = 55;
constexpr uint8_t kMessageSessionReportRequest = 56;
constexpr uint8_t kMessageSessionReportResponse = 57;

constexpr uint16_t kIeCreatePdr = 1;
constexpr uint16_t kIePdi = 2;
constexpr uint16_t kIeCreateFar = 3;
constexpr uint16_t kIeForwardingParameters = 4;
constexpr uint16_t kIeDuplicatingParameters = 5;
constexpr uint16_t kIeCreateUrr = 6;
constexpr uint16_t kIeCreateQer = 7;
constexpr uint16_t kIeCreatedPdr = 8;
constexpr uint16_t kIeCreatedFar = 9;
constexpr uint16_t kIeCreatedUrr = 10;
constexpr uint16_t kIeCreatedQer = 11;
constexpr uint16_t kIeUpdatePdr = 12;
constexpr uint16_t kIeUpdateFar = 13;
constexpr uint16_t kIeUpdateForwardingParameters = 14;
constexpr uint16_t kIeUpdateUrr = 15;
constexpr uint16_t kIeUpdateQer = 16;
constexpr uint16_t kIeRemovePdr = 17;
constexpr uint16_t kIeRemoveFar = 18;
constexpr uint16_t kIeRemoveUrr = 19;
constexpr uint16_t kIeRemoveQer = 20;
constexpr uint16_t kIeCause = 21;
constexpr uint16_t kIeSourceInterface = 22;
constexpr uint16_t kIeFTeid = 23;
constexpr uint16_t kIeNetworkInstance = 24;
constexpr uint16_t kIeDestinationInterface = 25;
constexpr uint16_t kIePrecedence = 29;
constexpr uint16_t kIeApplyAction = 30;
constexpr uint16_t kIePdrId = 56;
constexpr uint16_t kIeNodeId = 60;
constexpr uint16_t kIeOuterHeaderCreation = 84;
constexpr uint16_t kIeRecoveryTimeStamp = 96;
constexpr uint16_t kIeFarId = 108;

constexpr uint8_t kInterfaceAccess = 0;
constexpr uint8_t kInterfaceCore = 1;
constexpr uint8_t kInterfaceSgiN6Lan = 2;
constexpr uint8_t kInterfaceCpFunction = 3;

enum class DiagnosticCode : uint16_t {
    Ok = 0,
    PacketTooShort,
    MessageLengthMismatch,
    LengthOverflow,
    InvalidVersion,
    InvalidReservedBits,
    InvalidHeaderFlags,
    HeaderFieldTruncated,
    SFlagMismatch,
    UnknownMessageType,
    IeHeaderTruncated,
    IeLengthOutOfBounds,
    IeDepthExceeded,
    VendorIeTruncated,
    MalformedIeValue,
    MissingNodeId,
    MissingRecoveryTimeStamp,
    NodeIdentityMismatch,
    UnsupportedNodeId,
    AssociationNotFound,
    RecoveryTimeStampRollback,
    SequenceReplay,
    SequenceRegression,
    InvalidSeid,
    SessionNotFound,
    SessionAlreadyExists,
    CrossTenantSeidAccess,
    DuplicatePdrId,
    DuplicateFarId,
    MissingPdrId,
    MissingFarId,
    MissingFarReference,
    InvalidDestinationInterface,
    DestinationNetworkDenied,
    InvalidOuterHeaderEncoding,
    InvalidPolicy,
    InternalError
};

const char* diagnostic_code_name(DiagnosticCode code);

struct ByteSpan {
    const uint8_t* data = nullptr;
    size_t size = 0;

    const uint8_t& operator[](size_t index) const { return data[index]; }
    ByteSpan subspan(size_t offset, size_t count) const {
        return ByteSpan{data + offset, count};
    }
    bool empty() const { return size == 0; }
};

struct Diagnostic {
    DiagnosticCode code = DiagnosticCode::Ok;
    std::string code_name;
    std::string message;
    size_t offset = 0;
    uint32_t depth = 0;
    uint16_t ie_type = 0;
    uint16_t enterprise_id = 0;
    uint64_t seid = 0;
    std::string node_id;

    std::string to_text() const;
    std::string to_json() const;
};

struct IpAddress {
    bool is_ipv6 = false;
    std::array<uint8_t, 16> bytes{};

    std::string to_string() const;
};

struct Cidr {
    IpAddress network{};
    uint8_t prefix = 0;

    bool contains(const IpAddress& address) const;
};

bool parse_ipv4(const std::string& text, IpAddress& address);
bool parse_ipv6(const std::string& text, IpAddress& address);
bool parse_ip(const std::string& text, IpAddress& address);
bool parse_cidr(const std::string& text, Cidr& cidr);

enum class MessageClass : uint8_t { Node, Session, Unknown };

MessageClass message_class(uint8_t message_type);
bool is_node_message(uint8_t message_type);
bool is_session_message(uint8_t message_type);

struct PfcpHeader {
    uint8_t version = kPfcpVersion;
    uint8_t spare_bits = 0;
    bool mp = false;
    bool s = false;
    uint8_t message_type = 0;
    uint16_t message_length = 0;
    uint64_t seid = 0;
    uint32_t sequence_number = 0;
    uint8_t priority_byte = 0;
    uint8_t message_priority = 0;
    size_t header_size = 0;
    size_t payload_offset = 0;
    size_t sequence_offset = 0;
    MessageClass message_class = MessageClass::Unknown;
};

struct HeaderDecodeResult {
    bool ok = false;
    PfcpHeader header{};
    Diagnostic diagnostic{};
};

HeaderDecodeResult decode_header(ByteSpan packet);

struct IeNode {
    uint16_t raw_type = 0;
    uint16_t type = 0;
    bool vendor = false;
    uint16_t enterprise_id = 0;
    uint16_t declared_length = 0;
    size_t header_offset = 0;
    size_t value_offset = 0;
    uint32_t depth = 0;
    ByteSpan envelope{};
    ByteSpan value{};
    std::vector<IeNode> children;

    const IeNode* find_child(uint16_t ie_type) const;
    std::vector<const IeNode*> find_children(uint16_t ie_type) const;
};

struct IeParseResult {
    bool ok = false;
    std::vector<IeNode> ies;
    Diagnostic diagnostic{};
};

IeParseResult parse_ies(ByteSpan region,
                        uint32_t max_depth = 16U,
                        size_t base_offset = 0);

struct Policy {
    uint32_t max_ie_depth = 12U;
    size_t max_packet_bytes = 4U + 65535U;
    bool strict_reserved = true;
    bool require_association = true;
    bool enforce_tenant_binding = true;
    bool enforce_sequence = true;
    uint32_t max_sequence_step = 4096U;
    std::vector<uint8_t> allowed_destination_interfaces{
        kInterfaceAccess, kInterfaceSgiN6Lan};
    std::vector<std::string> allowed_destination_cidrs;
    std::vector<std::string> denied_destination_cidrs;
};

struct PdrRule {
    uint16_t pdr_id = 0;
    bool has_pdr_id = false;
    uint32_t far_id = 0;
    bool has_far_id = false;
};

struct FarRule {
    uint32_t far_id = 0;
    bool has_far_id = false;
    uint8_t apply_action = 0;
    bool has_apply_action = false;
    uint8_t destination_interface = 0;
    bool has_destination_interface = false;
    uint8_t outer_flags = 0;
    IpAddress outer_destination{};
    bool has_outer_destination = false;
};

struct RuleSet {
    std::map<uint16_t, PdrRule> pdrs;
    std::map<uint32_t, FarRule> fars;
};

struct ValidationReport {
    bool accepted = false;
    std::vector<Diagnostic> diagnostics;
    PfcpHeader header{};
    std::vector<IeNode> ies;
    uint64_t seid = 0;
    std::string node_id;
    std::string tenant_id;
    RuleSet rules;

    const Diagnostic* first_error() const;
    bool has_code(DiagnosticCode code) const;
    std::string to_text() const;
    std::string to_json() const;
};

struct AssociationInfo {
    std::string node_id;
    uint32_t recovery_time_stamp = 0;
};

struct SessionInfo {
    uint64_t seid = 0;
    std::string node_id;
    std::string tenant_id;
    size_t pdr_count = 0;
    size_t far_count = 0;
};

struct GuardSnapshot {
    std::vector<AssociationInfo> associations;
    std::vector<SessionInfo> sessions;
};

class PfcpGuard {
public:
    explicit PfcpGuard(Policy policy = Policy{});
    ~PfcpGuard();

    PfcpGuard(const PfcpGuard&) = delete;
    PfcpGuard& operator=(const PfcpGuard&) = delete;
    PfcpGuard(PfcpGuard&&) noexcept;
    PfcpGuard& operator=(PfcpGuard&&) noexcept;

    void set_tenant(const std::string& node_id, const std::string& tenant_id);
    bool establish_association(const std::string& node_id,
                               uint32_t recovery_time_stamp,
                               Diagnostic* error = nullptr);
    bool release_association(const std::string& node_id);
    void reset();

    ValidationReport inspect_span(ByteSpan packet,
                                  const std::string& peer_node_id = {});
    ValidationReport inspect(const uint8_t* data,
                             size_t size,
                             const std::string& peer_node_id = {});
    ValidationReport inspect(const std::vector<uint8_t>& packet,
                             const std::string& peer_node_id = {});

    GuardSnapshot snapshot() const;
    const Policy& policy() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pfcp_verify

#endif
