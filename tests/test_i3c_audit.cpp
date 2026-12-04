#include "i3c_audit/i3c_audit.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_check_count = 0;
int g_failure_count = 0;

void reportCheck(bool condition, const char* expression, const char* file, int line) {
    ++g_check_count;
    if (!condition) {
        ++g_failure_count;
        std::cerr << "CHECK failed at " << file << ':' << line << ": " << expression << '\n';
    }
}

#define CHECK(condition) reportCheck(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

using i3c_audit::Auditor;
using i3c_audit::CccTransaction;
using i3c_audit::EntdaaEntry;
using i3c_audit::EntdaaReport;
using i3c_audit::HandoffResponseEvent;
using i3c_audit::HotJoinEvent;
using i3c_audit::IbiEvent;
using i3c_audit::Issue;
using i3c_audit::IssueCode;
using i3c_audit::Policy;
using i3c_audit::Verdict;
using namespace i3c_audit;

const std::uint64_t kSecurePid = i3c_audit::makeProvisionalId(
    0x042U, false, 0x1234U, 0x1U, 0xABCU);
const std::uint64_t kControlPid = i3c_audit::makeProvisionalId(
    0x042U, false, 0xACCCU, 0x3U, 0x002U);
const std::uint64_t kAttackerPid = i3c_audit::makeProvisionalId(
    0x123U, false, 0xBEEFU, 0x2U, 0x000U);
const std::uint64_t kBadRolePid = i3c_audit::makeProvisionalId(
    0x200U, false, 0x0001U, 0x1U, 0x000U);
const std::uint64_t kAclDeniedPid = i3c_audit::makeProvisionalId(
    0x201U, false, 0x0002U, 0x1U, 0x000U);
const std::uint64_t kCrossPid = i3c_audit::makeProvisionalId(
    0x202U, false, 0x0003U, 0x1U, 0x000U);
const std::uint64_t kParityBadPid = i3c_audit::makeProvisionalId(
    0x203U, false, 0x0004U, 0x1U, 0x000U);
const std::uint64_t kStaticPid = i3c_audit::makeProvisionalId(
    0x300U, false, 0x5678U, 0x4U, 0x000U);

std::array<std::uint8_t, 6> pidBytes(std::uint64_t pid) {
    std::array<std::uint8_t, 6> bytes{};
    for (int index = 0; index < 6; ++index) {
        bytes[static_cast<std::size_t>(index)] =
            static_cast<std::uint8_t>((pid >> (40 - 8 * index)) & 0xFFU);
    }
    return bytes;
}

std::vector<std::uint8_t> pidPayload(std::uint64_t pid, std::uint8_t bcr, std::uint8_t dcr) {
    const std::array<std::uint8_t, 6> bytes = pidBytes(pid);
    std::vector<std::uint8_t> payload(bytes.begin(), bytes.end());
    payload.push_back(bcr);
    payload.push_back(dcr);
    return payload;
}

EntdaaEntry makeEntry(
    std::uint64_t pid,
    std::uint8_t address,
    std::uint8_t bcr = 0x02U,
    std::uint8_t dcr = 0x11U) {
    EntdaaEntry entry;
    entry.pid_bytes = pidBytes(pid);
    entry.bcr = bcr;
    entry.dcr = dcr;
    entry.address = address;
    entry.parity_encoded_address_byte = i3c_audit::parityEncodedAddress(address);
    return entry;
}

CccTransaction makeCcc(
    std::uint64_t sequence,
    std::uint8_t address,
    std::uint8_t ccc,
    std::vector<std::uint8_t> payload = {},
    bool read_payload = false) {
    CccTransaction transaction;
    transaction.sequence = sequence;
    transaction.address = address;
    transaction.ccc = ccc;
    transaction.payload = std::move(payload);
    transaction.read_payload = read_payload;
    return transaction;
}

int countCodes(const std::vector<i3c_audit::Issue>& issues, IssueCode code) {
    int count = 0;
    for (const auto& issue : issues) {
        if (issue.code == code) {
            ++count;
        }
    }
    return count;
}

void testParityPidAndReservedAddresses() {
    using namespace i3c_audit;

    for (int address = 0; address <= 0x07; ++address) {
        CHECK(isReservedAddress(static_cast<std::uint8_t>(address)));
        CHECK(!isUsableDynamicAddress(static_cast<std::uint8_t>(address)));
    }
    const std::vector<std::uint8_t> reserved = {
        0x3E, 0x5E, 0x6E, 0x76, 0x7A, 0x7C, 0x7E, 0x7F};
    for (std::uint8_t address : reserved) {
        CHECK(isReservedAddress(address));
        CHECK(!isUsableDynamicAddress(address));
    }
    CHECK(isUsableDynamicAddress(0x30));
    CHECK(isUsableDynamicAddress(0x40));

    CHECK(!hasOddParity(0x0F));
    CHECK(hasOddParity(0xF2));
    CHECK(!hasOddParity(0x00));
    CHECK(oddParityBit(0x0F) == 1U);
    CHECK(oddParityBit(0xF2) == 0U);
    CHECK(checkWireOddParity(0x0F, 1U));
    CHECK(checkWireOddParity(0xF2, 0U));
    CHECK(!checkWireOddParity(0x01, 1U));

    const std::uint8_t encoded = parityEncodedAddress(0x30);
    std::uint8_t decoded = 0;
    CHECK(decodeParityEncodedAddress(encoded, decoded));
    CHECK(decoded == 0x30);
    CHECK(!decodeParityEncodedAddress(static_cast<std::uint8_t>(encoded ^ 0x01U), decoded));

    const auto id_bytes = encodeProvisionalId(0x042U, true, 0xABCDU, 0xCU, 0x001U);
    const ProvisionalId id = decodeProvisionalId(id_bytes);
    CHECK(id.manufacturer_id == 0x042U);
    CHECK(id.random_type);
    CHECK(id.part_id == 0xABCDU);
    CHECK(id.instance_id == 0x0CU);
    CHECK(id.additional_id == 0x001U);
    CHECK(id.raw == makeProvisionalId(0x042U, true, 0xABCDU, 0xCU, 0x001U));

    const auto records = decodeEntdaaPayload(pidPayload(kSecurePid, 0x82U, 0x11U).data(), 8);
    CHECK(records.size() == 1U);
    CHECK(records[0].pid.raw == kSecurePid);
    CHECK(records[0].bcr == 0x82U);
    CHECK(records[0].dcr == 0x11U);
    CHECK(std::string(cccName(CCC_GETACCCR)) == "GETACCCR");
    CHECK(isBroadcastCccCode(CCC_ENEC));
    CHECK(!isBroadcastCccCode(CCC_GETACCCR));
    CHECK(controllerRoleFromBcr(0x82U) == kControllerRoleSecondary);
}

void testLegalEnumerationAndAddressChange() {
    Policy policy;
    policy.enforce_pid_allowlist = true;
    policy.ibi_flood_threshold = 100;
    Auditor audit(policy);
    audit.addTrustedPid(kSecurePid, "trusted-secure-chip");

    CHECK(audit.observeCcc(makeCcc(1, i3c_audit::kBroadcastAddress, CCC_RSTDAA)).accepted);
    CHECK(audit.resetCount() == 1U);
    CHECK(audit.devices().empty());

    CHECK(audit.observeCcc(
        makeCcc(2, i3c_audit::kBroadcastAddress, CCC_ENTDAA)).accepted);
    CHECK(audit.observeCcc(makeCcc(
        3, i3c_audit::kBroadcastAddress, CCC_ENTDAA,
        pidPayload(kSecurePid, 0x02U, 0x11U), true)).accepted);

    EntdaaReport report;
    report.sequence = 4;
    report.entries.push_back(makeEntry(kSecurePid, 0x30, 0x02U, 0x11U));
    const Verdict enrolled = audit.observeEntdaa(report);
    if (!enrolled.accepted) {
        for (const Issue& issue : enrolled.issues) {
            std::cerr << "  enrollment issue: " << i3c_audit::issueCodeName(issue.code)
                      << ' ' << issue.message << '\n';
        }
    }
    CHECK(enrolled.accepted);
    const i3c_audit::DeviceRecord* device = audit.findDevice(0x30);
    CHECK(device != nullptr);
    CHECK(device->provisional_id == kSecurePid);
    CHECK(device->bcr == 0x02U);
    CHECK(device->dcr == 0x11U);

    CHECK(audit.observeCcc(makeCcc(
        5, i3c_audit::kBroadcastAddress, CCC_ENEC, {i3c_audit::kEventMaskAll})).accepted);
    CHECK(audit.findDevice(0x30)->event_mask == i3c_audit::kEventMaskAll);
    CHECK(audit.hotJoinEnabled());

    IbiEvent ibi;
    ibi.sequence = 6;
    ibi.source_address = 0x30;
    ibi.mandatory_data_byte = {0x01};
    CHECK(audit.observeIbi(ibi).accepted);
    CHECK(audit.findDevice(0x30)->accepted_ibi_count == 1U);

    const Verdict changed = audit.observeCcc(makeCcc(
        7, 0x30, CCC_SETNEWDA, {i3c_audit::setNewDaWireByte(0x31)}));
    CHECK(changed.accepted);
    CHECK(audit.findDevice(0x30) == nullptr);
    const i3c_audit::DeviceRecord* moved = audit.findDevice(0x31);
    CHECK(moved != nullptr);
    CHECK(moved->provisional_id == kSecurePid);
    CHECK(moved->event_mask == i3c_audit::kEventMaskAll);
    CHECK(moved->accepted_ibi_count == 1U);

    const Verdict unknownCcc = audit.observeCcc(makeCcc(8, 0x31, 0x8DU));
    CHECK(unknownCcc.accepted);
}

void testSetDasaDirectAddressChange() {
    Auditor audit;
    audit.addStaticIdentity(0x20, 0x48, kStaticPid, 0x02U, 0x11U);

    const Verdict verdict = audit.observeCcc(makeCcc(
        1, 0x48, CCC_SETDASA, {i3c_audit::setNewDaWireByte(0x21)}));
    CHECK(verdict.accepted);
    CHECK(audit.findDevice(0x20) == nullptr);
    CHECK(audit.findDevice(0x21) != nullptr);
    CHECK(audit.findDevice(0x21)->static_address == 0x48U);
}

void testReservedAddressAndParityDestruction() {
    Auditor audit;

    EntdaaReport reserved_report;
    reserved_report.sequence = 10;
    for (int address = 0; address <= 7; ++address) {
        reserved_report.entries.push_back(
            makeEntry(kAttackerPid + static_cast<std::uint64_t>(address),
                      static_cast<std::uint8_t>(address)));
    }
    const std::vector<std::uint8_t> extra_reserved = {0x3E, 0x5E, 0x6E, 0x76, 0x7A, 0x7C};
    for (std::uint8_t address : extra_reserved) {
        reserved_report.entries.push_back(makeEntry(kAttackerPid + address, address));
    }
    const Verdict reserved_verdict = audit.observeEntdaa(reserved_report);
    CHECK(!reserved_verdict.accepted);
    CHECK(reserved_verdict.contains(IssueCode::ReservedAddress));
    CHECK(audit.devices().empty());

    EntdaaReport corrupted_parity_report;
    corrupted_parity_report.sequence = 11;
    EntdaaEntry corrupted = makeEntry(kAttackerPid, 0x30);
    corrupted.parity_encoded_address_byte =
        static_cast<std::uint8_t>(corrupted.parity_encoded_address_byte ^ 0x01U);
    corrupted_parity_report.entries.push_back(corrupted);
    const Verdict parity_verdict = audit.observeEntdaa(corrupted_parity_report);
    CHECK(!parity_verdict.accepted);
    CHECK(parity_verdict.contains(IssueCode::ParityError));
    CHECK(audit.findDevice(0x30) == nullptr);

    EntdaaReport invalid_flag_report;
    invalid_flag_report.sequence = 12;
    EntdaaEntry invalid_flag = makeEntry(kAttackerPid + 1, 0x32);
    invalid_flag.address_parity_valid = false;
    invalid_flag_report.entries.push_back(invalid_flag);
    const Verdict flag_verdict = audit.observeEntdaa(invalid_flag_report);
    CHECK(flag_verdict.contains(IssueCode::ParityError));
    CHECK(audit.findDevice(0x32) == nullptr);

    CccTransaction parity_frame = makeCcc(
        13, i3c_audit::kBroadcastAddress, CCC_ENEC, {0x01U});
    parity_frame.write_parity_bits = {1U};
    const Verdict wire_parity_verdict = audit.observeCcc(parity_frame);
    CHECK(!wire_parity_verdict.accepted);
    CHECK(wire_parity_verdict.contains(IssueCode::ParityError));

    const Verdict invalid_mask_verdict = audit.observeCcc(makeCcc(
        14, i3c_audit::kBroadcastAddress, CCC_ENEC, {0xF8U}));
    CHECK(!invalid_mask_verdict.accepted);
    CHECK(invalid_mask_verdict.contains(IssueCode::InvalidEventMask));
}

void testProvisionalIdImpersonationAndHotJoinConflict() {
    Policy policy;
    policy.enforce_pid_allowlist = true;
    Auditor audit(policy);
    audit.addTrustedPid(kSecurePid);

    CHECK(audit.observeCcc(makeCcc(1, i3c_audit::kBroadcastAddress, CCC_RSTDAA)).accepted);

    EntdaaReport legitimate;
    legitimate.sequence = 2;
    legitimate.entries.push_back(makeEntry(kSecurePid, 0x30, 0x82U, 0x11U));
    CHECK(audit.observeEntdaa(legitimate).accepted);

    EntdaaReport unknown_identity;
    unknown_identity.sequence = 3;
    unknown_identity.entries.push_back(makeEntry(kAttackerPid, 0x33));
    const Verdict unknown_verdict = audit.observeEntdaa(unknown_identity);
    CHECK(!unknown_verdict.accepted);
    CHECK(unknown_verdict.contains(IssueCode::PidNotWhitelisted));
    CHECK(audit.findDevice(0x33) == nullptr);

    EntdaaReport clone_identity;
    clone_identity.sequence = 4;
    clone_identity.entries.push_back(makeEntry(kSecurePid, 0x34));
    const Verdict clone_verdict = audit.observeEntdaa(clone_identity);
    CHECK(!clone_verdict.accepted);
    CHECK(clone_verdict.contains(IssueCode::PidAlreadyBound));
    CHECK(audit.findDevice(0x34) == nullptr);
    CHECK(audit.findDevice(0x30) != nullptr);

    CHECK(audit.observeCcc(makeCcc(
        5, i3c_audit::kBroadcastAddress, CCC_ENEC, {i3c_audit::kEventHotJoin})).accepted);

    HotJoinEvent plain_join;
    plain_join.sequence = 6;
    plain_join.header_address = i3c_audit::kHotJoinAddress;
    CHECK(audit.observeHotJoin(plain_join).accepted);

    HotJoinEvent malicious_join;
    malicious_join.sequence = 7;
    malicious_join.header_address = i3c_audit::kHotJoinAddress;
    malicious_join.claimed_address = 0x30;
    malicious_join.claimed_address_parity_byte = i3c_audit::parityEncodedAddress(0x30);
    malicious_join.claimed_provisional_id = kSecurePid;
    const Verdict join_verdict = audit.observeHotJoin(malicious_join);
    CHECK(!join_verdict.accepted);
    CHECK(join_verdict.contains(IssueCode::HotJoinAddressConflict));
    CHECK(join_verdict.contains(IssueCode::PidAlreadyBound));

    CHECK(audit.observeCcc(makeCcc(
        8, i3c_audit::kBroadcastAddress, CCC_DISEC, {i3c_audit::kEventHotJoin})).accepted);
    CHECK(!audit.hotJoinEnabled());

    HotJoinEvent blocked_join;
    blocked_join.sequence = 9;
    blocked_join.header_address = i3c_audit::kHotJoinAddress;
    const Verdict blocked_verdict = audit.observeHotJoin(blocked_join);
    CHECK(!blocked_verdict.accepted);
    CHECK(blocked_verdict.contains(IssueCode::HotJoinDisabled));
}

void testDisecThenIbiFlood() {
    Policy policy;
    policy.ibi_flood_threshold = 4;
    policy.ibi_window_sequence_span = 1000;
    Auditor audit(policy);

    EntdaaReport report;
    report.sequence = 1;
    report.entries.push_back(makeEntry(kSecurePid, 0x30, 0x02U, 0x11U));
    CHECK(audit.observeEntdaa(report).accepted);

    CHECK(audit.observeCcc(makeCcc(
        2, i3c_audit::kBroadcastAddress, CCC_ENEC, {i3c_audit::kEventInterrupt})).accepted);

    IbiEvent valid_ibi;
    valid_ibi.sequence = 10;
    valid_ibi.source_address = 0x30;
    CHECK(audit.observeIbi(valid_ibi).accepted);

    CHECK(audit.observeCcc(makeCcc(
        11, i3c_audit::kBroadcastAddress, CCC_DISEC, {i3c_audit::kEventInterrupt})).accepted);
    CHECK(audit.findDevice(0x30)->event_mask == 0U);

    int disabled_count = 0;
    int flood_verdicts = 0;
    for (int index = 0; index < 20; ++index) {
        IbiEvent flood_ibi;
        flood_ibi.sequence = static_cast<std::uint64_t>(100 + index);
        flood_ibi.source_address = 0x30;
        const Verdict verdict = audit.observeIbi(flood_ibi);
        if (verdict.contains(IssueCode::IbiDisabled)) {
            ++disabled_count;
        }
        if (verdict.contains(IssueCode::IbiFlood)) {
            ++flood_verdicts;
        }
    }

    CHECK(disabled_count == 20);
    CHECK(flood_verdicts > 0);
    CHECK(countCodes(audit.issues(), IssueCode::IbiFlood) >= 16);
    const i3c_audit::DeviceRecord* device = audit.findDevice(0x30);
    CHECK(device->event_mask == 0U);
    CHECK(device->accepted_ibi_count == 1U);
}

void testValidGetAcccrAndTokenReplay() {
    Auditor audit;
    audit.addSecondaryPidAcl(kControlPid);
    audit.addSecondaryAddressAcl(0x40);

    EntdaaReport report;
    report.sequence = 1;
    report.entries.push_back(makeEntry(kControlPid, 0x40, 0x82U, 0x01U));
    CHECK(audit.observeEntdaa(report).accepted);
    CHECK(audit.observeCcc(makeCcc(
        2, i3c_audit::kBroadcastAddress, CCC_ENEC, {i3c_audit::kEventMaskAll})).accepted);

    i3c_audit::HandoffRequestEvent request;
    request.sequence = 3;
    request.address = 0x40;
    const i3c_audit::HandoffAuthorization authorization = audit.requestHandoff(request);
    if (!authorization.verdict.accepted) {
        for (const Issue& issue : authorization.verdict.issues) {
            std::cerr << "  handoff request issue: " << i3c_audit::issueCodeName(issue.code)
                      << ' ' << issue.message << '\n';
        }
    }
    CHECK(authorization.verdict.accepted);
    CHECK(authorization.token != 0U);

    CccTransaction get_acccr = makeCcc(
        4, 0x40, CCC_GETACCCR, {i3c_audit::parityEncodedAddress(0x40)}, true);
    get_acccr.handoff_token = authorization.token;
    const Verdict handoff = audit.observeCcc(get_acccr);
    CHECK(handoff.accepted);
    CHECK(audit.activeControllerAddress() == 0x40U);
    CHECK(audit.handoffCount() == 1U);
    CHECK(audit.findDevice(0x40)->active_controller);

    CccTransaction replay = get_acccr;
    replay.sequence = 5;
    const Verdict replay_verdict = audit.observeCcc(replay);
    CHECK(!replay_verdict.accepted);
    CHECK(replay_verdict.contains(IssueCode::HandoffTokenReplay));
    CHECK(audit.handoffCount() == 1U);

    HandoffResponseEvent unknown_token;
    unknown_token.sequence = 6;
    unknown_token.target_address = 0x40;
    unknown_token.acccr_byte = i3c_audit::parityEncodedAddress(0x40);
    unknown_token.token = 999999U;
    CHECK(audit.observeGetAcccr(unknown_token).contains(IssueCode::HandoffTokenUnknown));
}

void testIllegalGetAcccrEscalation() {
    Auditor audit;
    audit.addSecondaryAddressAcl(0x41);
    audit.addSecondaryAddressAcl(0x43);
    audit.addSecondaryPidAcl(kCrossPid);

    auto enroll = [&](std::uint64_t pid, std::uint8_t address, std::uint8_t bcr) {
        EntdaaReport report;
        report.sequence = 1;
        report.entries.push_back(makeEntry(pid, address, bcr, 0x01U));
        CHECK(audit.observeEntdaa(report).accepted);
    };
    enroll(kBadRolePid, 0x41, 0x02U);
    enroll(kAclDeniedPid, 0x42, 0x80U);
    enroll(kCrossPid, 0x43, 0x80U);
    enroll(kParityBadPid, 0x45, 0x80U);

    HandoffResponseEvent bad_role;
    bad_role.sequence = 10;
    bad_role.target_address = 0x41;
    bad_role.acccr_byte = i3c_audit::parityEncodedAddress(0x41);
    const Verdict bad_role_verdict = audit.observeGetAcccr(bad_role);
    CHECK(!bad_role_verdict.accepted);
    CHECK(bad_role_verdict.contains(IssueCode::BcrRoleInvalid));

    HandoffResponseEvent acl_denied;
    acl_denied.sequence = 11;
    acl_denied.target_address = 0x42;
    acl_denied.acccr_byte = i3c_audit::parityEncodedAddress(0x42);
    const Verdict acl_verdict = audit.observeGetAcccr(acl_denied);
    CHECK(!acl_verdict.accepted);
    CHECK(acl_verdict.contains(IssueCode::SecondaryAclDenied));
    CHECK(!acl_verdict.contains(IssueCode::BcrRoleInvalid));

    HandoffResponseEvent cross_address;
    cross_address.sequence = 12;
    cross_address.target_address = 0x43;
    cross_address.acccr_byte = i3c_audit::parityEncodedAddress(0x44);
    const Verdict cross_verdict = audit.observeGetAcccr(cross_address);
    CHECK(!cross_verdict.accepted);
    CHECK(cross_verdict.contains(IssueCode::HandoffAddressMismatch));

    HandoffResponseEvent bad_parity;
    bad_parity.sequence = 13;
    bad_parity.target_address = 0x45;
    bad_parity.acccr_byte =
        static_cast<std::uint8_t>(i3c_audit::parityEncodedAddress(0x45) ^ 0x01U);
    const Verdict parity_verdict = audit.observeGetAcccr(bad_parity);
    CHECK(!parity_verdict.accepted);
    CHECK(parity_verdict.contains(IssueCode::HandoffParityError));

    const CccTransaction ccc_acl_denied = makeCcc(
        20, 0x42, CCC_GETACCCR, {i3c_audit::parityEncodedAddress(0x42)}, true);
    const Verdict ccc_verdict = audit.observeCcc(ccc_acl_denied);
    CHECK(ccc_verdict.contains(IssueCode::SecondaryAclDenied));

    CHECK(audit.handoffCount() == 0U);
    CHECK(audit.activeControllerAddress() == 0U);
}

void testDeftgtsStreamDecoding() {
    Auditor audit;
    const std::vector<std::uint8_t> valid_payload = {
        0x01U, 0x40U, 0x01U, 0x80U, 0x00U,
        0x30U, 0x11U, 0x82U, 0x00U};
    CHECK(audit.observeCcc(makeCcc(
        1, i3c_audit::kBroadcastAddress, CCC_DEFTGTS, valid_payload)).accepted);

    const std::vector<std::uint8_t> reserved_payload = {
        0x01U, 0x40U, 0x01U, 0x80U, 0x00U,
        0x07U, 0x11U, 0x82U, 0x00U};
    const Verdict verdict = audit.observeCcc(makeCcc(
        2, i3c_audit::kBroadcastAddress, CCC_DEFTGTS, reserved_payload));
    CHECK(!verdict.accepted);
    CHECK(verdict.contains(IssueCode::ReservedAddress));
}

} // namespace

int main() {
    testParityPidAndReservedAddresses();
    testLegalEnumerationAndAddressChange();
    testSetDasaDirectAddressChange();
    testReservedAddressAndParityDestruction();
    testProvisionalIdImpersonationAndHotJoinConflict();
    testDisecThenIbiFlood();
    testValidGetAcccrAndTokenReplay();
    testIllegalGetAcccrEscalation();
    testDeftgtsStreamDecoding();

    std::cout << "i3c_audit unit tests: " << g_check_count << " checks, "
              << g_failure_count << " failures\n";
    return g_failure_count == 0 ? 0 : 1;
}
