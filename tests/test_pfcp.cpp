#include "pfcp_verify/pfcp_verify.hpp"

#include <cstdlib>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace pfcp_verify;
using Bytes = std::vector<uint8_t>;

Bytes& operator+=(Bytes& left, const Bytes& right) {
    left.insert(left.end(), right.begin(), right.end());
    return left;
}

Bytes operator+(const Bytes& left, const Bytes& right) {
    Bytes result = left;
    result += right;
    return result;
}

int g_checks = 0;
int g_failures = 0;

void report_check_failure(const char* expression, const char* file, int line) {
    ++g_failures;
    std::cerr << "CHECK failed at " << file << ':' << line << ": " << expression << '\n';
}

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        ++g_checks;                                                                              \
        if (!(condition)) {                                                                      \
            report_check_failure(#condition, __FILE__, __LINE__);                                \
        }                                                                                        \
    } while (0)

void expect_code(const ValidationReport& report, DiagnosticCode code) {
    ++g_checks;
    if (!report.has_code(code)) {
        ++g_failures;
        std::cerr << "Expected diagnostic " << diagnostic_code_name(code)
                  << " but report was:\n"
                  << report.to_text() << '\n';
    }
}

void expect_accepted(const ValidationReport& report) {
    ++g_checks;
    if (!report.accepted) {
        ++g_failures;
        std::cerr << "Expected accepted report:\n" << report.to_text() << '\n';
    }
}

Bytes u16_be(uint16_t value) {
    return Bytes{static_cast<uint8_t>((value >> 8) & 0x00FFU),
                 static_cast<uint8_t>(value & 0x00FFU)};
}

Bytes u24_be(uint32_t value) {
    return Bytes{static_cast<uint8_t>((value >> 16) & 0xFFU),
                 static_cast<uint8_t>((value >> 8) & 0xFFU),
                 static_cast<uint8_t>(value & 0xFFU)};
}

Bytes u32_be(uint32_t value) {
    return Bytes{static_cast<uint8_t>((value >> 24) & 0xFFU),
                 static_cast<uint8_t>((value >> 16) & 0xFFU),
                 static_cast<uint8_t>((value >> 8) & 0xFFU),
                 static_cast<uint8_t>(value & 0xFFU)};
}

Bytes u64_be(uint64_t value) {
    Bytes result;
    for (int shift = 56; shift >= 0; shift -= 8) {
        result.push_back(static_cast<uint8_t>((value >> static_cast<unsigned>(shift)) &
                                              0xFFU));
    }
    return result;
}

void append_u16(Bytes& output, uint16_t value) {
    const Bytes encoded = u16_be(value);
    output.insert(output.end(), encoded.begin(), encoded.end());
}

void append_u24(Bytes& output, uint32_t value) {
    const Bytes encoded = u24_be(value);
    output.insert(output.end(), encoded.begin(), encoded.end());
}

void append_u32(Bytes& output, uint32_t value) {
    const Bytes encoded = u32_be(value);
    output.insert(output.end(), encoded.begin(), encoded.end());
}

void append_u64(Bytes& output, uint64_t value) {
    const Bytes encoded = u64_be(value);
    output.insert(output.end(), encoded.begin(), encoded.end());
}

Bytes tlv(uint16_t type, const Bytes& value) {
    Bytes result;
    append_u16(result, type);
    append_u16(result, static_cast<uint16_t>(value.size()));
    result.insert(result.end(), value.begin(), value.end());
    return result;
}

Bytes vendor_ie(uint16_t custom_type, uint16_t enterprise_id, const Bytes& value) {
    Bytes content = u16_be(enterprise_id);
    content.insert(content.end(), value.begin(), value.end());
    const uint16_t raw_type =
        static_cast<uint16_t>(0x8000U | static_cast<unsigned>(custom_type & 0x7FFFU));
    return tlv(raw_type, content);
}

Bytes grouped(uint16_t type, const Bytes& children) {
    return tlv(type, children);
}

Bytes ie_u16(uint16_t type, uint16_t value) {
    return tlv(type, u16_be(value));
}

Bytes ie_u32(uint16_t type, uint32_t value) {
    return tlv(type, u32_be(value));
}

Bytes ipv4_bytes(const std::string& text) {
    IpAddress address;
    if (!parse_ipv4(text, address)) {
        std::cerr << "Invalid test IPv4 address: " << text << '\n';
        std::abort();
    }
    return Bytes(address.bytes.begin(), address.bytes.begin() + 4);
}

Bytes node_id_ipv4(const std::string& address) {
    Bytes value{0x00};
    const Bytes ip = ipv4_bytes(address);
    value.insert(value.end(), ip.begin(), ip.end());
    return tlv(kIeNodeId, value);
}

Bytes recovery_ie(uint32_t timestamp) {
    return tlv(kIeRecoveryTimeStamp, u32_be(timestamp));
}

Bytes destination_interface_ie(uint8_t interface_value) {
    return tlv(kIeDestinationInterface, Bytes{interface_value});
}

Bytes outer_header_ipv4(uint32_t teid, const std::string& destination) {
    Bytes value;
    value.push_back(0x01U);
    append_u32(value, teid);
    const Bytes address = ipv4_bytes(destination);
    value.insert(value.end(), address.begin(), address.end());
    return tlv(kIeOuterHeaderCreation, value);
}

Bytes pdr_ie(uint16_t pdr_id, uint32_t far_id, const Bytes& extra = Bytes{}) {
    Bytes children = ie_u16(kIePdrId, pdr_id);
    children += ie_u16(kIePrecedence, 100U);
    const Bytes pdi = grouped(kIePdi, tlv(kIeSourceInterface, Bytes{kInterfaceAccess}));
    children += pdi;
    children += ie_u32(kIeFarId, far_id);
    children += extra;
    return grouped(kIeCreatePdr, children);
}

Bytes far_ie(uint32_t far_id,
             uint8_t interface_value,
             const std::string& destination,
             bool update_operation = false) {
    Bytes forwarding_children = destination_interface_ie(interface_value);
    forwarding_children += outer_header_ipv4(0x11223344U, destination);
    const uint16_t parameters_type = update_operation
                                         ? kIeUpdateForwardingParameters
                                         : kIeForwardingParameters;
    const Bytes parameters = grouped(parameters_type, forwarding_children);

    Bytes children = ie_u32(kIeFarId, far_id);
    children += tlv(kIeApplyAction, Bytes{0x02U});
    children += parameters;

    const uint16_t far_type = update_operation ? kIeUpdateFar : kIeCreateFar;
    return grouped(far_type, children);
}

Bytes make_message(uint8_t message_type,
                   uint32_t sequence,
                   const Bytes& payload,
                   bool session_message = false,
                   uint64_t seid = 0,
                   bool message_priority_flag = false,
                   uint8_t priority = 0) {
    Bytes body;
    if (session_message) {
        append_u64(body, seid);
        append_u24(body, sequence);
        body.push_back(message_priority_flag
                           ? static_cast<uint8_t>((priority & 0x0FU) << 4)
                           : static_cast<uint8_t>(0));
    } else {
        append_u24(body, sequence);
        body.push_back(0U);
    }

    Bytes packet;
    uint8_t flags = 0x20U;
    if (message_priority_flag) {
        flags = static_cast<uint8_t>(flags | kFlagMp);
    }
    if (session_message) {
        flags = static_cast<uint8_t>(flags | kFlagS);
    }
    packet.push_back(flags);
    packet.push_back(message_type);
    const uint16_t message_length =
        static_cast<uint16_t>(body.size() + payload.size());
    append_u16(packet, message_length);
    packet.insert(packet.end(), body.begin(), body.end());
    packet.insert(packet.end(), payload.begin(), payload.end());
    return packet;
}

Bytes association_setup_packet(uint32_t sequence,
                               const std::string& node_id,
                               uint32_t recovery_timestamp) {
    Bytes payload = node_id_ipv4(node_id);
    payload += recovery_ie(recovery_timestamp);
    return make_message(kMessageAssociationSetupRequest, sequence, payload);
}

Bytes heartbeat_packet(uint32_t sequence, const Bytes& payload = Bytes{}) {
    return make_message(kMessageHeartbeatRequest, sequence, payload);
}

Bytes session_establish_packet(uint32_t sequence,
                               uint64_t seid,
                               const std::string& node_id,
                               const std::vector<Bytes>& pdrs,
                               const std::vector<Bytes>& fars) {
    Bytes payload = node_id_ipv4(node_id);
    for (const Bytes& ie : pdrs) {
        payload.insert(payload.end(), ie.begin(), ie.end());
    }
    for (const Bytes& ie : fars) {
        payload.insert(payload.end(), ie.begin(), ie.end());
    }
    return make_message(kMessageSessionEstablishmentRequest, sequence, payload, true, seid);
}

Bytes session_modification_packet(uint32_t sequence,
                                 uint64_t seid,
                                 const std::string& node_id,
                                 uint16_t pdr_id,
                                 uint32_t far_id,
                                 uint8_t interface_value,
                                 const std::string& destination) {
    Bytes payload = node_id_ipv4(node_id);
    const Bytes update_pdr_children =
        ie_u16(kIePdrId, pdr_id) + ie_u32(kIeFarId, far_id);
    payload += grouped(kIeUpdatePdr, update_pdr_children);
    payload += far_ie(far_id, interface_value, destination, true);
    return make_message(kMessageSessionModificationRequest, sequence, payload, true, seid);
}

Bytes session_deletion_packet(uint32_t sequence,
                              uint64_t seid,
                              const std::string& node_id) {
    const Bytes payload = node_id_ipv4(node_id);
    return make_message(kMessageSessionDeletionRequest, sequence, payload, true, seid);
}

Policy test_policy() {
    Policy policy;
    policy.max_ie_depth = 8U;
    policy.require_association = true;
    policy.enforce_tenant_binding = true;
    policy.enforce_sequence = true;
    policy.allowed_destination_interfaces = {kInterfaceAccess};
    policy.allowed_destination_cidrs = {"10.20.10.0/24"};
    policy.denied_destination_cidrs = {"127.0.0.0/8"};
    return policy;
}

const SessionInfo* find_session(const GuardSnapshot& snapshot, uint64_t seid) {
    for (const SessionInfo& session : snapshot.sessions) {
        if (session.seid == seid) {
            return &session;
        }
    }
    return nullptr;
}

size_t count_vendor_ies(const std::vector<IeNode>& ies) {
    size_t count = 0;
    for (const IeNode& ie : ies) {
        if (ie.vendor) {
            ++count;
        }
        count += count_vendor_ies(ie.children);
    }
    return count;
}

void test_header_and_cidr_decoding() {
    std::cout << "  header and CIDR decoding\n";

    const Bytes node_packet = association_setup_packet(0x123456U, "10.1.0.1", 1000U);
    const HeaderDecodeResult node_header =
        decode_header(ByteSpan{node_packet.data(), node_packet.size()});
    CHECK(node_header.ok);
    CHECK(node_header.header.s == false);
    CHECK(node_header.header.version == 1U);
    CHECK(node_header.header.mp == false);
    CHECK(node_header.header.message_type == kMessageAssociationSetupRequest);
    CHECK(node_header.header.sequence_number == 0x123456U);
    CHECK(node_header.header.header_size == 8U);
    CHECK(node_header.header.payload_offset == 8U);
    CHECK(node_header.header.message_class == MessageClass::Node);

    const Bytes session_packet =
        make_message(kMessageSessionEstablishmentRequest, 0xABCDEFU, Bytes{}, true,
                     0x0102030405060708ULL);
    const HeaderDecodeResult session_header =
        decode_header(ByteSpan{session_packet.data(), session_packet.size()});
    CHECK(session_header.ok);
    CHECK(session_header.header.s == true);
    CHECK(session_header.header.seid == 0x0102030405060708ULL);
    CHECK(session_header.header.sequence_number == 0xABCDEFU);
    CHECK(session_header.header.header_size == 16U);
    CHECK(session_header.header.payload_offset == 16U);
    CHECK(session_header.header.message_class == MessageClass::Session);

    Bytes bad_version = node_packet;
    bad_version[0] = 0x10U;
    CHECK(!decode_header(ByteSpan{bad_version.data(), bad_version.size()}).ok);

    Bytes bad_spare = node_packet;
    bad_spare[0] = 0x24U;
    const HeaderDecodeResult spare_result =
        decode_header(ByteSpan{bad_spare.data(), bad_spare.size()});
    CHECK(!spare_result.ok);
    CHECK(spare_result.diagnostic.code == DiagnosticCode::InvalidReservedBits);

    Bytes length_overflow = heartbeat_packet(1U);
    length_overflow[2] = 0x00U;
    length_overflow[3] = 0xFFU;
    const HeaderDecodeResult overflow_result =
        decode_header(ByteSpan{length_overflow.data(), length_overflow.size()});
    CHECK(!overflow_result.ok);
    CHECK(overflow_result.diagnostic.code == DiagnosticCode::LengthOverflow);

    Bytes trailing_bytes = heartbeat_packet(1U);
    trailing_bytes.push_back(0xAAU);
    const HeaderDecodeResult trailing_result =
        decode_header(ByteSpan{trailing_bytes.data(), trailing_bytes.size()});
    CHECK(!trailing_result.ok);
    CHECK(trailing_result.diagnostic.code == DiagnosticCode::MessageLengthMismatch);

    Cidr allowed;
    CHECK(parse_cidr("10.20.10.0/24", allowed));
    IpAddress address;
    CHECK(parse_ipv4("10.20.10.77", address));
    CHECK(allowed.contains(address));
    IpAddress outside;
    CHECK(parse_ipv4("10.20.11.77", outside));
    CHECK(!allowed.contains(outside));
    Cidr invalid_prefix;
    CHECK(!parse_cidr("10.0.0.0/33", invalid_prefix));
}

void test_vendor_ie_encoding() {
    std::cout << "  vendor IE parsing\n";

    const Bytes vendor = vendor_ie(9001U, 42U, Bytes{0xDEU, 0xADU});
    const IeParseResult parsed = parse_ies(ByteSpan{vendor.data(), vendor.size()});
    CHECK(parsed.ok);
    CHECK(parsed.ies.size() == 1U);
    const IeNode& ie = parsed.ies.front();
    CHECK(ie.vendor);
    CHECK(ie.raw_type == 0xA329U);
    CHECK(ie.type == 0x2329U);
    CHECK(ie.enterprise_id == 42U);
    CHECK(ie.value.size == 2U);
    CHECK(ie.value.data[0] == 0xDEU);
    CHECK(ie.value.data[1] == 0xADU);

    const Bytes truncated_vendor = tlv(static_cast<uint16_t>(0x8000U | 1U), Bytes{0x01U});
    const IeParseResult truncated =
        parse_ies(ByteSpan{truncated_vendor.data(), truncated_vendor.size()});
    CHECK(!truncated.ok);
    CHECK(truncated.diagnostic.code == DiagnosticCode::VendorIeTruncated);
}

void test_happy_association_establishment_and_modification() {
    std::cout << "  happy path: association, establish, modify, delete\n";

    PfcpGuard guard(test_policy());
    const ValidationReport association =
        guard.inspect(association_setup_packet(1U, "10.1.0.1", 1000U));
    expect_accepted(association);
    guard.set_tenant("10.1.0.1", "tenant-alpha");

    const Bytes vendor = vendor_ie(9100U, 22111U, Bytes{0x01U, 0x02U});
    const Bytes pdr = pdr_ie(100U, 200U, vendor);
    const Bytes far = far_ie(200U, kInterfaceAccess, "10.20.10.10");
    const std::vector<Bytes> pdrs{pdr};
    const std::vector<Bytes> fars{far};
    const uint64_t seid = 0x1122334455667788ULL;

    const ValidationReport established =
        guard.inspect(session_establish_packet(2U, seid, "10.1.0.1", pdrs, fars));
    expect_accepted(established);
    CHECK(established.tenant_id == "tenant-alpha");
    CHECK(count_vendor_ies(established.ies) == 1U);
    CHECK(established.rules.pdrs.size() == 1U);
    CHECK(established.rules.fars.size() == 1U);
    const auto established_far = established.rules.fars.find(200U);
    CHECK(established_far != established.rules.fars.end());
    if (established_far != established.rules.fars.end()) {
        CHECK(established_far->second.has_outer_destination);
        CHECK(established_far->second.outer_destination.to_string() == "10.20.10.10");
    }

    GuardSnapshot snapshot = guard.snapshot();
    const SessionInfo* session = find_session(snapshot, seid);
    CHECK(session != nullptr);
    if (session != nullptr) {
        CHECK(session->node_id == "10.1.0.1");
        CHECK(session->tenant_id == "tenant-alpha");
        CHECK(session->pdr_count == 1U);
        CHECK(session->far_count == 1U);
    }

    const ValidationReport modified = guard.inspect(
        session_modification_packet(3U, seid, "10.1.0.1", 100U, 200U,
                                   kInterfaceAccess, "10.20.10.20"));
    expect_accepted(modified);
    const auto modified_far = modified.rules.fars.find(200U);
    CHECK(modified_far != modified.rules.fars.end());
    if (modified_far != modified.rules.fars.end()) {
        CHECK(modified_far->second.outer_destination.to_string() == "10.20.10.20");
    }

    const ValidationReport deleted =
        guard.inspect(session_deletion_packet(4U, seid, "10.1.0.1"));
    expect_accepted(deleted);
    CHECK(find_session(guard.snapshot(), seid) == nullptr);
}

void test_s_flag_mismatch() {
    std::cout << "  S flag mismatch rejection\n";

    PfcpGuard guard(Policy{});
    Bytes node_payload = node_id_ipv4("10.1.0.1");
    node_payload += recovery_ie(1000U);
    const Bytes node_message_with_s =
        make_message(kMessageAssociationSetupRequest, 1U, node_payload, true, 0x99ULL);
    const ValidationReport wrong_node = guard.inspect(node_message_with_s);
    CHECK(!wrong_node.accepted);
    expect_code(wrong_node, DiagnosticCode::SFlagMismatch);

    const Bytes session_payload = far_ie(1U, kInterfaceAccess, "10.20.10.10");
    const Bytes session_message_without_s =
        make_message(kMessageSessionEstablishmentRequest, 1U, session_payload, false);
    const ValidationReport wrong_session = guard.inspect(session_message_without_s);
    CHECK(!wrong_session.accepted);
    expect_code(wrong_session, DiagnosticCode::SFlagMismatch);
}

void test_grouped_ie_boundary_and_depth() {
    std::cout << "  grouped IE boundary and recursion depth\n";

    PfcpGuard guard(test_policy());

    Bytes bad_pdi;
    append_u16(bad_pdi, kIePdi);
    append_u16(bad_pdi, 100U);
    bad_pdi.insert(bad_pdi.end(), 8U, static_cast<uint8_t>(0xABU));

    Bytes outer_pdr_content = ie_u16(kIePdrId, 7U);
    outer_pdr_content += bad_pdi;
    const Bytes outer_pdr = grouped(kIeCreatePdr, outer_pdr_content);
    const Bytes boundary_packet =
        make_message(kMessageSessionEstablishmentRequest, 1U, outer_pdr, true, 0x42U);
    const ValidationReport boundary_report = guard.inspect(boundary_packet);
    CHECK(!boundary_report.accepted);
    expect_code(boundary_report, DiagnosticCode::IeLengthOutOfBounds);
    CHECK(!boundary_report.diagnostics.empty());
    if (!boundary_report.diagnostics.empty()) {
        CHECK(boundary_report.diagnostics.front().offset == 26U);
    }

    auto build_nested = [](auto&& self, int remaining) -> Bytes {
        if (remaining == 0) {
            return ie_u16(kIePdrId, 1U);
        }
        return grouped(kIeCreatePdr, self(self, remaining - 1));
    };
    const Bytes deep_ie = build_nested(build_nested, 6);
    Policy depth_policy = test_policy();
    depth_policy.max_ie_depth = 4U;
    PfcpGuard depth_guard(depth_policy);
    const Bytes depth_packet =
        session_establish_packet(2U, 0x43U, "10.1.0.1", {deep_ie}, {});
    const ValidationReport depth_report = depth_guard.inspect(depth_packet);
    CHECK(!depth_report.accepted);
    expect_code(depth_report, DiagnosticCode::IeDepthExceeded);
}

void test_duplicate_pdr_and_far_shadowing() {
    std::cout << "  duplicate PDR/FAR shadowing\n";

    PfcpGuard pdr_guard(test_policy());
    CHECK(pdr_guard.establish_association("10.1.0.1", 1000U));
    const Bytes duplicate_pdr_1 = pdr_ie(500U, 700U);
    const Bytes duplicate_pdr_2 = pdr_ie(500U, 700U);
    const Bytes far = far_ie(700U, kInterfaceAccess, "10.20.10.10");
    const std::vector<Bytes> pdrs{duplicate_pdr_1, duplicate_pdr_2};
    const std::vector<Bytes> fars{far};
    const ValidationReport duplicate_pdr_report =
        pdr_guard.inspect(session_establish_packet(1U, 0x500U, "10.1.0.1", pdrs, fars));
    CHECK(!duplicate_pdr_report.accepted);
    expect_code(duplicate_pdr_report, DiagnosticCode::DuplicatePdrId);
    CHECK(find_session(pdr_guard.snapshot(), 0x500U) == nullptr);

    PfcpGuard far_guard(test_policy());
    CHECK(far_guard.establish_association("10.1.0.1", 1000U));
    const Bytes duplicate_far_1 = far_ie(800U, kInterfaceAccess, "10.20.10.10");
    const Bytes duplicate_far_2 = far_ie(800U, kInterfaceAccess, "10.20.10.11");
    const Bytes pdr = pdr_ie(501U, 800U);
    const std::vector<Bytes> pdr_list{pdr};
    const std::vector<Bytes> far_list{duplicate_far_1, duplicate_far_2};
    const ValidationReport duplicate_far_report =
        far_guard.inspect(session_establish_packet(1U, 0x501U, "10.1.0.1", pdr_list, far_list));
    CHECK(!duplicate_far_report.accepted);
    expect_code(duplicate_far_report, DiagnosticCode::DuplicateFarId);
    CHECK(find_session(far_guard.snapshot(), 0x501U) == nullptr);

    PfcpGuard reference_guard(test_policy());
    CHECK(reference_guard.establish_association("10.1.0.1", 1000U));
    const Bytes dangling_pdr = pdr_ie(600U, 999U);
    const std::vector<Bytes> dangling_pdrs{dangling_pdr};
    const std::vector<Bytes> no_fars{};
    const ValidationReport missing_reference = reference_guard.inspect(
        session_establish_packet(1U, 0x600U, "10.1.0.1", dangling_pdrs, no_fars));
    CHECK(!missing_reference.accepted);
    expect_code(missing_reference, DiagnosticCode::MissingFarReference);
}

void test_cross_tenant_seid_access() {
    std::cout << "  cross-tenant SEID authorization\n";

    PfcpGuard guard(test_policy());
    CHECK(guard.establish_association("10.1.0.1", 1000U));
    CHECK(guard.establish_association("10.2.0.2", 2000U));
    guard.set_tenant("10.1.0.1", "tenant-alpha");
    guard.set_tenant("10.2.0.2", "tenant-beta");

    const uint64_t seid = 0xAABBCCDD00112233ULL;
    const Bytes pdr = pdr_ie(10U, 20U);
    const Bytes far = far_ie(20U, kInterfaceAccess, "10.20.10.10");
    const std::vector<Bytes> pdrs{pdr};
    const std::vector<Bytes> fars{far};
    const ValidationReport establish =
        guard.inspect(session_establish_packet(1U, seid, "10.1.0.1", pdrs, fars));
    expect_accepted(establish);

    const ValidationReport attacker_modify = guard.inspect(
        session_modification_packet(2U, seid, "10.2.0.2", 10U, 20U,
                                   kInterfaceAccess, "10.20.10.99"));
    CHECK(!attacker_modify.accepted);
    expect_code(attacker_modify, DiagnosticCode::CrossTenantSeidAccess);

    const ValidationReport attacker_delete =
        guard.inspect(session_deletion_packet(3U, seid, "10.2.0.2"));
    CHECK(!attacker_delete.accepted);
    expect_code(attacker_delete, DiagnosticCode::CrossTenantSeidAccess);

    const GuardSnapshot snapshot = guard.snapshot();
    const SessionInfo* session = find_session(snapshot, seid);
    CHECK(session != nullptr);
    if (session != nullptr) {
        CHECK(session->node_id == "10.1.0.1");
        CHECK(session->tenant_id == "tenant-alpha");
    }

    const ValidationReport owner_delete =
        guard.inspect(session_deletion_packet(4U, seid, "10.1.0.1"));
    expect_accepted(owner_delete);
    CHECK(find_session(guard.snapshot(), seid) == nullptr);
}

void test_malicious_far_redirect_and_diagnostics() {
    std::cout << "  malicious FAR outer-header redirect\n";

    PfcpGuard guard(test_policy());
    CHECK(guard.establish_association("10.1.0.1", 1000U));

    const Bytes core_far = far_ie(1U, kInterfaceCore, "10.0.0.5");
    const Bytes core_pdr = pdr_ie(1U, 1U);
    const std::vector<Bytes> core_pdrs{core_pdr};
    const std::vector<Bytes> core_fars{core_far};
    const ValidationReport core_redirect = guard.inspect(
        session_establish_packet(1U, 0x700U, "10.1.0.1", core_pdrs, core_fars));
    CHECK(!core_redirect.accepted);
    expect_code(core_redirect, DiagnosticCode::InvalidDestinationInterface);
    expect_code(core_redirect, DiagnosticCode::DestinationNetworkDenied);
    CHECK(core_redirect.to_json().find("DESTINATION_NETWORK_DENIED") != std::string::npos);
    CHECK(core_redirect.to_text().find("10.0.0.5") != std::string::npos);
    CHECK(find_session(guard.snapshot(), 0x700U) == nullptr);

    const Bytes cross_tenant_far = far_ie(2U, kInterfaceAccess, "10.30.30.7");
    const Bytes cross_tenant_pdr = pdr_ie(2U, 2U);
    const std::vector<Bytes> cross_pdrs{cross_tenant_pdr};
    const std::vector<Bytes> cross_fars{cross_tenant_far};
    const ValidationReport cross_redirect = guard.inspect(
        session_establish_packet(2U, 0x701U, "10.1.0.1", cross_pdrs, cross_fars));
    CHECK(!cross_redirect.accepted);
    expect_code(cross_redirect, DiagnosticCode::DestinationNetworkDenied);

    const Bytes management_far = far_ie(3U, kInterfaceCpFunction, "192.168.1.10");
    const Bytes management_pdr = pdr_ie(3U, 3U);
    const std::vector<Bytes> management_pdrs{management_pdr};
    const std::vector<Bytes> management_fars{management_far};
    const ValidationReport management_redirect = guard.inspect(
        session_establish_packet(3U, 0x702U, "10.1.0.1", management_pdrs, management_fars));
    CHECK(!management_redirect.accepted);
    expect_code(management_redirect, DiagnosticCode::InvalidDestinationInterface);
    expect_code(management_redirect, DiagnosticCode::DestinationNetworkDenied);

    const Bytes allowed_far = far_ie(4U, kInterfaceAccess, "10.20.10.42");
    const Bytes allowed_pdr = pdr_ie(4U, 4U);
    const std::vector<Bytes> allowed_pdrs{allowed_pdr};
    const std::vector<Bytes> allowed_fars{allowed_far};
    const ValidationReport allowed = guard.inspect(
        session_establish_packet(4U, 0x703U, "10.1.0.1", allowed_pdrs, allowed_fars));
    expect_accepted(allowed);
}

void test_sequence_wrap_replay_and_recovery_rollback() {
    std::cout << "  sequence wrap/replay and recovery rollback\n";

    Policy sequence_policy = test_policy();
    sequence_policy.require_association = false;
    PfcpGuard sequence_guard(sequence_policy);
    CHECK(sequence_guard.establish_association("sequence-node", 1000U));

    auto heartbeat = [&](uint32_t sequence) {
        return sequence_guard.inspect(heartbeat_packet(sequence), "sequence-node");
    };
    expect_accepted(heartbeat(0xFFFFFEU));
    expect_accepted(heartbeat(0xFFFFFFU));
    expect_accepted(heartbeat(0x000000U));

    const ValidationReport replay_high = heartbeat(0xFFFFFFU);
    CHECK(!replay_high.accepted);
    expect_code(replay_high, DiagnosticCode::SequenceReplay);

    const ValidationReport replay_zero = heartbeat(0x000000U);
    CHECK(!replay_zero.accepted);
    expect_code(replay_zero, DiagnosticCode::SequenceReplay);

    expect_accepted(heartbeat(0x000001U));

    PfcpGuard recovery_guard(test_policy());
    const ValidationReport first_setup =
        recovery_guard.inspect(association_setup_packet(1U, "10.9.0.9", 1000U));
    expect_accepted(first_setup);

    const ValidationReport rolled_back =
        recovery_guard.inspect(association_setup_packet(2U, "10.9.0.9", 999U));
    CHECK(!rolled_back.accepted);
    expect_code(rolled_back, DiagnosticCode::RecoveryTimeStampRollback);

    const GuardSnapshot after_rollback = recovery_guard.snapshot();
    const AssociationInfo* association = nullptr;
    for (const AssociationInfo& info : after_rollback.associations) {
        if (info.node_id == "10.9.0.9") {
            association = &info;
        }
    }
    CHECK(association != nullptr);
    if (association != nullptr) {
        CHECK(association->recovery_time_stamp == 1000U);
    }

    const ValidationReport newer_setup =
        recovery_guard.inspect(association_setup_packet(3U, "10.9.0.9", 1001U));
    expect_accepted(newer_setup);
    for (const AssociationInfo& info : recovery_guard.snapshot().associations) {
        if (info.node_id == "10.9.0.9") {
            CHECK(info.recovery_time_stamp == 1001U);
        }
    }

    Diagnostic direct_error;
    CHECK(!recovery_guard.establish_association("10.9.0.9", 500U, &direct_error));
    CHECK(direct_error.code == DiagnosticCode::RecoveryTimeStampRollback);
}

void test_empty_packet_diagnostic() {
    std::cout << "  empty packet diagnostic\n";
    PfcpGuard guard(Policy{});
    const ValidationReport report = guard.inspect(nullptr, 0U);
    CHECK(!report.accepted);
    expect_code(report, DiagnosticCode::PacketTooShort);
    const std::string json = report.to_json();
    CHECK(json.find("PACKET_TOO_SHORT") != std::string::npos);
}

}  // namespace

int main() {
    std::cout << "PFCP verification library offline unit tests\n";
    test_header_and_cidr_decoding();
    test_vendor_ie_encoding();
    test_happy_association_establishment_and_modification();
    test_s_flag_mismatch();
    test_grouped_ie_boundary_and_depth();
    test_duplicate_pdr_and_far_shadowing();
    test_cross_tenant_seid_access();
    test_malicious_far_redirect_and_diagnostics();
    test_sequence_wrap_replay_and_recovery_rollback();
    test_empty_packet_diagnostic();

    std::cout << "\nTotal checks: " << g_checks << ", failures: " << g_failures << '\n';
    if (g_failures != 0) {
        return 1;
    }
    std::cout << "All PFCP tests passed.\n";
    return 0;
}
