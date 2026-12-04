#include "i3c_audit/i3c_audit.hpp"

#include <algorithm>
#include <sstream>
#include <utility>

namespace i3c_audit {

const char* issueCodeName(IssueCode code) {
    switch (code) {
    case IssueCode::None: return "none";
    case IssueCode::MalformedFrame: return "malformed_frame";
    case IssueCode::UnknownCcc: return "unknown_ccc";
    case IssueCode::RoutingError: return "ccc_routing_error";
    case IssueCode::ReservedAddress: return "reserved_address";
    case IssueCode::ParityError: return "parity_error";
    case IssueCode::InvalidEventMask: return "invalid_event_mask";
    case IssueCode::UnknownDevice: return "unknown_device";
    case IssueCode::AddressInUse: return "address_in_use";
    case IssueCode::PidNotWhitelisted: return "pid_not_whitelisted";
    case IssueCode::PidAlreadyBound: return "pid_already_bound";
    case IssueCode::HotJoinDisabled: return "hot_join_disabled";
    case IssueCode::HotJoinAddressConflict: return "hot_join_address_conflict";
    case IssueCode::IbiUnknownDevice: return "ibi_unknown_device";
    case IssueCode::IbiDisabled: return "ibi_disabled_by_disec";
    case IssueCode::IbiFlood: return "ibi_flood";
    case IssueCode::BcrRoleInvalid: return "bcr_role_invalid";
    case IssueCode::SecondaryAclDenied: return "secondary_acl_denied";
    case IssueCode::HandoffRequestUnknownDevice: return "handoff_request_unknown_device";
    case IssueCode::ControllerRequestDisabled: return "controller_request_disabled";
    case IssueCode::HandoffAddressMismatch: return "handoff_address_mismatch";
    case IssueCode::HandoffParityError: return "handoff_parity_error";
    case IssueCode::HandoffTokenUnknown: return "handoff_token_unknown";
    case IssueCode::HandoffTokenReplay: return "handoff_token_replay";
    case IssueCode::HandoffTargetUnknown: return "handoff_target_unknown";
    }
    return "unknown_issue";
}

bool Verdict::contains(IssueCode code) const {
    return find(code) != nullptr;
}

const Issue* Verdict::find(IssueCode code) const {
    for (const Issue& issue : issues) {
        if (issue.code == code) {
            return &issue;
        }
    }
    return nullptr;
}

int popcount8(std::uint8_t value) {
    int count = 0;
    for (int bit = 0; bit < 8; ++bit) {
        count += static_cast<int>((value >> bit) & 1U);
    }
    return count;
}

bool hasOddParity(std::uint8_t value) {
    return (popcount8(value) & 1) != 0;
}

std::uint8_t oddParityBit(std::uint8_t data_byte) {
    return static_cast<std::uint8_t>((popcount8(data_byte) & 1) == 0 ? 1U : 0U);
}

std::uint8_t parityEncodedAddress(std::uint8_t address7) {
    const std::uint8_t shifted = static_cast<std::uint8_t>((address7 & 0x7FU) << 1);
    return static_cast<std::uint8_t>(shifted | oddParityBit(address7));
}

bool decodeParityEncodedAddress(std::uint8_t wire_byte, std::uint8_t& address7) {
    if (!hasOddParity(wire_byte)) {
        return false;
    }
    address7 = static_cast<std::uint8_t>(wire_byte >> 1);
    return address7 <= 0x7FU;
}

bool checkWireOddParity(std::uint8_t data_byte, std::uint8_t parity_bit) {
    return ((popcount8(data_byte) + static_cast<int>(parity_bit & 1U)) & 1) == 1;
}

std::uint64_t loadBe48(const std::uint8_t* bytes) {
    std::uint64_t value = 0;
    for (int index = 0; index < 6; ++index) {
        value = (value << 8) | bytes[index];
    }
    return value;
}

std::uint8_t setNewDaWireByte(std::uint8_t new_address7) {
    return static_cast<std::uint8_t>((new_address7 & 0x7FU) << 1);
}

std::uint8_t decodeCccAddressByte(std::uint8_t wire_byte) {
    return static_cast<std::uint8_t>(wire_byte >> 1);
}

bool isReservedAddress(std::uint8_t address) {
    if (address <= 0x07U) {
        return true;
    }
    switch (address) {
    case 0x3E:
    case 0x5E:
    case 0x6E:
    case 0x76:
    case 0x7A:
    case 0x7C:
    case 0x7E:
    case 0x7F:
        return true;
    default:
        return false;
    }
}

bool isUsableDynamicAddress(std::uint8_t address) {
    return address <= 0x7FU && !isReservedAddress(address);
}

std::uint64_t makeProvisionalId(
    std::uint16_t manufacturer_id,
    bool random_type,
    std::uint16_t part_id,
    std::uint8_t instance_id,
    std::uint16_t additional_id) {
    std::uint64_t raw = 0;
    raw |= static_cast<std::uint64_t>(manufacturer_id & 0x7FFFU) << 33;
    raw |= static_cast<std::uint64_t>(random_type ? 1U : 0U) << 32;
    raw |= static_cast<std::uint64_t>(part_id & 0xFFFFU) << 16;
    raw |= static_cast<std::uint64_t>(instance_id & 0x0FU) << 12;
    raw |= static_cast<std::uint64_t>(additional_id & 0x0FFFU);
    return raw;
}

std::array<std::uint8_t, 6> encodeProvisionalId(
    std::uint16_t manufacturer_id,
    bool random_type,
    std::uint16_t part_id,
    std::uint8_t instance_id,
    std::uint16_t additional_id) {
    const std::uint64_t raw = makeProvisionalId(
        manufacturer_id, random_type, part_id, instance_id, additional_id);
    std::array<std::uint8_t, 6> bytes{};
    for (int index = 0; index < 6; ++index) {
        bytes[static_cast<std::size_t>(index)] =
            static_cast<std::uint8_t>((raw >> (40 - 8 * index)) & 0xFFU);
    }
    return bytes;
}

ProvisionalId decodeProvisionalId(const std::array<std::uint8_t, 6>& bytes) {
    return decodeProvisionalId(bytes.data(), bytes.size());
}

ProvisionalId decodeProvisionalId(const std::uint8_t* bytes, std::size_t length) {
    ProvisionalId id;
    if (bytes == nullptr || length < 6) {
        return id;
    }
    id.raw = loadBe48(bytes);
    id.manufacturer_id = static_cast<std::uint16_t>((id.raw >> 33) & 0x7FFFU);
    id.random_type = ((id.raw >> 32) & 1U) != 0;
    id.part_id = static_cast<std::uint16_t>((id.raw >> 16) & 0xFFFFU);
    id.instance_id = static_cast<std::uint8_t>((id.raw >> 12) & 0x0FU);
    id.additional_id = static_cast<std::uint16_t>(id.raw & 0x0FFFU);
    return id;
}

std::vector<EntdaaRecord> decodeEntdaaPayload(const std::uint8_t* data, std::size_t length) {
    std::vector<EntdaaRecord> records;
    if (data == nullptr || (length % 8U) != 0) {
        return records;
    }
    for (std::size_t offset = 0; offset < length; offset += 8U) {
        EntdaaRecord record;
        record.pid = decodeProvisionalId(data + offset, 6);
        record.bcr = data[offset + 6];
        record.dcr = data[offset + 7];
        records.push_back(record);
    }
    return records;
}

bool isBroadcastCccCode(std::uint8_t ccc) {
    return (ccc & 0x80U) == 0;
}

std::uint8_t controllerRoleFromBcr(std::uint8_t bcr) {
    return static_cast<std::uint8_t>((bcr >> 6) & 0x03U);
}

std::string cccName(std::uint8_t ccc) {
    switch (ccc) {
    case CCC_ENEC: return "ENEC";
    case CCC_DISEC: return "DISEC";
    case CCC_ENTAS0_HOT_JOIN_HEADER: return "ENTAS0_OR_HOT_JOIN_HEADER";
    case CCC_RSTDAA: return "RSTDAA";
    case CCC_ENTDAA: return "ENTDAA";
    case CCC_DEFTGTS: return "DEFTGTS";
    case CCC_SETDASA: return "SETDASA";
    case CCC_SETNEWDA: return "SETNEWDA";
    case CCC_GETACCCR: return "GETACCCR";
    case CCC_ENEC_DIRECT: return "ENEC_DIRECT";
    case CCC_DISEC_DIRECT: return "DISEC_DIRECT";
    default: {
        std::ostringstream stream;
        stream << "CCC_0x" << std::hex << static_cast<unsigned>(ccc);
        return stream.str();
    }
    }
}

Auditor::Auditor(Policy policy) : policy_(std::move(policy)) {}

Issue Auditor::makeIssue(
    std::uint64_t sequence,
    IssueCode code,
    std::uint8_t address,
    std::uint64_t provisional_id,
    std::string message) const {
    Issue issue;
    issue.sequence = sequence;
    issue.code = code;
    issue.address = address;
    issue.provisional_id = provisional_id;
    issue.message = message.empty() ? issueCodeName(code) : std::move(message);
    return issue;
}

Verdict Auditor::complete(std::vector<Issue> issues) {
    for (const Issue& issue : issues) {
        issues_.push_back(issue);
    }
    Verdict verdict;
    verdict.accepted = issues.empty();
    verdict.issues = std::move(issues);
    return verdict;
}

void Auditor::addTrustedPid(std::uint64_t provisional_id, std::string label) {
    trusted_pids_.insert(provisional_id);
    if (!label.empty()) {
        trusted_labels_[provisional_id] = std::move(label);
    }
}

void Auditor::addSecondaryPidAcl(std::uint64_t provisional_id) {
    secondary_pid_acl_.insert(provisional_id);
}

void Auditor::addSecondaryAddressAcl(std::uint8_t address) {
    secondary_address_acl_.insert(address);
}

void Auditor::addStaticIdentity(
    std::uint8_t dynamic_address,
    std::uint8_t static_address,
    std::uint64_t provisional_id,
    std::uint8_t bcr,
    std::uint8_t dcr) {
    DeviceRecord device;
    device.address = dynamic_address;
    device.static_address = static_address;
    device.provisional_id = provisional_id;
    device.pid_info = decodeProvisionalId(encodeProvisionalId(
        static_cast<std::uint16_t>((provisional_id >> 33) & 0x7FFFU),
        ((provisional_id >> 32) & 1U) != 0,
        static_cast<std::uint16_t>((provisional_id >> 16) & 0xFFFFU),
        static_cast<std::uint8_t>((provisional_id >> 12) & 0x0FU),
        static_cast<std::uint16_t>(provisional_id & 0x0FFFU)).data(), 6);
    device.bcr = bcr;
    device.dcr = dcr;
    devices_[dynamic_address] = std::move(device);
}

void Auditor::resetBindings(std::uint64_t sequence) {
    (void)sequence;
    devices_.clear();
    handoff_tokens_.clear();
    ibi_windows_.clear();
    active_controller_address_ = 0;
    hot_join_enabled_ = false;
    ++reset_count_;
}

const std::map<std::uint8_t, DeviceRecord>& Auditor::devices() const {
    return devices_;
}

const std::vector<Issue>& Auditor::issues() const {
    return issues_;
}

bool Auditor::isTrustedPid(std::uint64_t provisional_id) const {
    return trusted_pids_.find(provisional_id) != trusted_pids_.end();
}

bool Auditor::isSecondaryAclAllowed(const DeviceRecord& device) const {
    if (secondary_pid_acl_.find(device.provisional_id) != secondary_pid_acl_.end()) {
        return true;
    }
    return secondary_address_acl_.find(device.address) != secondary_address_acl_.end() ||
           secondary_address_acl_.find(device.static_address) != secondary_address_acl_.end();
}

const DeviceRecord* Auditor::findDevice(std::uint8_t address) const {
    const auto iterator = devices_.find(address);
    return iterator == devices_.end() ? nullptr : &iterator->second;
}

DeviceRecord* Auditor::findDeviceMutable(std::uint8_t address) {
    auto iterator = devices_.find(address);
    return iterator == devices_.end() ? nullptr : &iterator->second;
}

DeviceRecord* Auditor::findByStaticAddress(std::uint8_t static_address) {
    for (auto& entry : devices_) {
        if (entry.second.static_address == static_address) {
            return &entry.second;
        }
    }
    return nullptr;
}

bool Auditor::addressOccupied(std::uint8_t address, const DeviceRecord* except) const {
    for (const auto& entry : devices_) {
        if (entry.first == address && &entry.second != except) {
            return true;
        }
    }
    return false;
}

std::uint64_t Auditor::activeControllerAddress() const {
    return active_controller_address_;
}

std::uint64_t Auditor::handoffCount() const {
    return handoff_count_;
}

std::uint64_t Auditor::resetCount() const {
    return reset_count_;
}

bool Auditor::hotJoinEnabled() const {
    return hot_join_enabled_;
}

Verdict Auditor::validateWriteParity(
    const CccTransaction& transaction,
    std::vector<Issue>& issues) const {
    if (!policy_.validate_parity || transaction.write_parity_bits.empty()) {
        return Verdict{true, {}};
    }
    if (transaction.write_parity_bits.size() != transaction.payload.size()) {
        issues.push_back(makeIssue(
            transaction.sequence, IssueCode::ParityError, transaction.address, 0,
            "parity bit count does not match payload byte count"));
        return Verdict{false, issues};
    }
    for (std::size_t index = 0; index < transaction.payload.size(); ++index) {
        if (!checkWireOddParity(transaction.payload[index], transaction.write_parity_bits[index])) {
            issues.push_back(makeIssue(
                transaction.sequence, IssueCode::ParityError, transaction.address, 0,
                "write data word failed odd parity check"));
        }
    }
    return Verdict{issues.empty(), issues};
}

Verdict Auditor::processEventControl(const CccTransaction& transaction, bool enable) {
    std::vector<Issue> issues;
    if (transaction.payload.size() != 1U) {
        issues.push_back(makeIssue(
            transaction.sequence, IssueCode::MalformedFrame, transaction.address, 0,
            "ENEC/DISEC requires one event mask byte"));
        return complete(std::move(issues));
    }

    const std::uint8_t raw_mask = transaction.payload[0];
    const std::uint8_t mask = static_cast<std::uint8_t>(raw_mask & kEventMaskAll);
    if ((raw_mask & static_cast<std::uint8_t>(~kEventMaskAll)) != 0) {
        issues.push_back(makeIssue(
            transaction.sequence, IssueCode::InvalidEventMask, transaction.address, 0,
            "event mask contains reserved bits"));
        return complete(std::move(issues));
    }

    const bool broadcast_ccc = transaction.ccc == CCC_ENEC || transaction.ccc == CCC_DISEC;
    const bool directed_ccc = transaction.ccc == CCC_ENEC_DIRECT || transaction.ccc == CCC_DISEC_DIRECT;
    const bool broadcast_header = transaction.address == kBroadcastAddress;
    if ((broadcast_ccc && !broadcast_header) || (directed_ccc && broadcast_header)) {
        issues.push_back(makeIssue(
            transaction.sequence, IssueCode::RoutingError, transaction.address, 0,
            "CCC direction does not match address header"));
        return complete(std::move(issues));
    }

    if (broadcast_header) {
        for (auto& entry : devices_) {
            DeviceRecord& device = entry.second;
            if (enable) {
                device.event_mask = static_cast<std::uint8_t>(device.event_mask | mask);
            } else {
                device.event_mask = static_cast<std::uint8_t>(device.event_mask & ~mask);
            }
        }
        if (enable) {
            hot_join_enabled_ = hot_join_enabled_ || (mask & kEventHotJoin) != 0;
        } else if ((mask & kEventHotJoin) != 0) {
            hot_join_enabled_ = false;
        }
    } else {
        DeviceRecord* device = findDeviceMutable(transaction.address);
        if (device == nullptr) {
            issues.push_back(makeIssue(
                transaction.sequence, IssueCode::UnknownDevice, transaction.address, 0,
                "direct ENEC/DISEC target is not bound"));
        } else if (enable) {
            device->event_mask = static_cast<std::uint8_t>(device->event_mask | mask);
        } else {
            device->event_mask = static_cast<std::uint8_t>(device->event_mask & ~mask);
        }
    }

    return complete(std::move(issues));
}

Verdict Auditor::processEntdaaCcc(const CccTransaction& transaction) {
    std::vector<Issue> issues;
    if (transaction.address != kBroadcastAddress) {
        issues.push_back(makeIssue(
            transaction.sequence, IssueCode::RoutingError, transaction.address, 0,
            "ENTDAA must use broadcast header 0x7E"));
    }
    if (transaction.read_payload) {
        if (transaction.payload.size() % 8U != 0) {
            issues.push_back(makeIssue(
                transaction.sequence, IssueCode::MalformedFrame, transaction.address, 0,
                "ENTDAA response must contain 8-byte PID/BCR/DCR records"));
        } else {
            decodeEntdaaPayload(transaction.payload.data(), transaction.payload.size());
        }
    } else if (!transaction.payload.empty()) {
        issues.push_back(makeIssue(
            transaction.sequence, IssueCode::MalformedFrame, transaction.address, 0,
            "ENTDAA command has no payload"));
    }
    return complete(std::move(issues));
}

Verdict Auditor::processDefTgts(const CccTransaction& transaction) {
    std::vector<Issue> issues;
    if (transaction.payload.size() >= 5U) {
        const std::uint8_t target_count = transaction.payload[0];
        const std::size_t expected_length = 5U + static_cast<std::size_t>(target_count) * 4U;
        if (transaction.payload.size() == expected_length) {
            const std::uint8_t active_address = transaction.payload[1];
            if (policy_.validate_address_reservation && isReservedAddress(active_address)) {
                issues.push_back(makeIssue(
                    transaction.sequence, IssueCode::ReservedAddress, active_address, 0,
                    "DEFTGTS active controller address is reserved"));
            }
            for (std::uint8_t index = 0; index < target_count; ++index) {
                const std::size_t offset = 5U + static_cast<std::size_t>(index) * 4U;
                const std::uint8_t target_address = transaction.payload[offset];
                if (policy_.validate_address_reservation && isReservedAddress(target_address)) {
                    issues.push_back(makeIssue(
                        transaction.sequence, IssueCode::ReservedAddress, target_address, 0,
                        "DEFTGTS target address is reserved"));
                }
            }
        }
    }
    return complete(std::move(issues));
}

Verdict Auditor::processAddressCcc(const CccTransaction& transaction, bool from_static_header) {
    std::vector<Issue> issues;
    if (transaction.payload.size() != 1U) {
        issues.push_back(makeIssue(
            transaction.sequence, IssueCode::MalformedFrame, transaction.address, 0,
            "SETDASA/SETNEWDA requires one address byte"));
        return complete(std::move(issues));
    }

    const std::uint8_t wire_byte = transaction.payload[0];
    std::uint8_t new_address = static_cast<std::uint8_t>(wire_byte >> 1);
    if ((wire_byte & 0x01U) != 0) {
        std::uint8_t decoded_address = 0;
        if (policy_.validate_parity && !decodeParityEncodedAddress(wire_byte, decoded_address)) {
            issues.push_back(makeIssue(
                transaction.sequence, IssueCode::ParityError, transaction.address, 0,
                "address byte with parity LSB failed odd parity"));
        } else {
            new_address = decoded_address;
        }
    }

    if (policy_.validate_address_reservation && isReservedAddress(new_address)) {
        issues.push_back(makeIssue(
            transaction.sequence, IssueCode::ReservedAddress, new_address, 0,
            "new dynamic address is in a reserved slot"));
    }

    DeviceRecord* device = findDeviceMutable(transaction.address);
    if (device == nullptr && from_static_header) {
        device = findByStaticAddress(transaction.address);
    }
    if (device == nullptr) {
        issues.push_back(makeIssue(
            transaction.sequence, IssueCode::UnknownDevice, transaction.address, 0,
            "address-change CCC target is not in dynamic address table"));
    }
    if (device != nullptr && addressOccupied(new_address, device)) {
        issues.push_back(makeIssue(
            transaction.sequence, IssueCode::AddressInUse, new_address, device->provisional_id,
            "address change would overwrite an already allocated address"));
    }

    if (!issues.empty()) {
        return complete(std::move(issues));
    }

    DeviceRecord updated = *device;
    const std::uint8_t old_address = updated.address;
    devices_.erase(old_address);
    updated.address = new_address;
    devices_.emplace(new_address, std::move(updated));
    return complete({});
}

Verdict Auditor::observeEntdaa(const EntdaaReport& report) {
    std::vector<Issue> issues;
    for (const EntdaaEntry& entry : report.entries) {
        std::vector<Issue> entry_issues;
        const std::uint64_t pid = loadBe48(entry.pid_bytes.data());
        const ProvisionalId pid_info = decodeProvisionalId(entry.pid_bytes);

        if (policy_.validate_address_reservation && isReservedAddress(entry.address)) {
            entry_issues.push_back(makeIssue(
                report.sequence, IssueCode::ReservedAddress, entry.address, pid,
                "ENTDAA assigned address is reserved"));
        }

        if (!entry.address_parity_valid) {
            entry_issues.push_back(makeIssue(
                report.sequence, IssueCode::ParityError, entry.address, pid,
                "ENTDAA dynamic address parity check failed"));
        } else if (entry.parity_encoded_address_byte != 0) {
            std::uint8_t decoded_address = 0;
            if (!decodeParityEncodedAddress(entry.parity_encoded_address_byte, decoded_address) ||
                decoded_address != entry.address) {
                entry_issues.push_back(makeIssue(
                    report.sequence, IssueCode::ParityError, entry.address, pid,
                    "ENTDAA address/parity byte is inconsistent"));
            }
        }

        if (policy_.enforce_pid_allowlist && !isTrustedPid(pid)) {
            entry_issues.push_back(makeIssue(
                report.sequence, IssueCode::PidNotWhitelisted, entry.address, pid,
                "Provisional ID is not in the trusted whitelist"));
        }

        for (const auto& bound : devices_) {
            if (bound.second.provisional_id == pid) {
                entry_issues.push_back(makeIssue(
                    report.sequence, IssueCode::PidAlreadyBound, entry.address, pid,
                    "Provisional ID is already bound to another dynamic address"));
                break;
            }
        }

        if (devices_.find(entry.address) != devices_.end()) {
            entry_issues.push_back(makeIssue(
                report.sequence, IssueCode::AddressInUse, entry.address, pid,
                "ENTDAA assignment targets an occupied dynamic address"));
        }

        if (!entry_issues.empty()) {
            issues.insert(issues.end(), entry_issues.begin(), entry_issues.end());
            continue;
        }

        DeviceRecord device;
        device.address = entry.address;
        device.provisional_id = pid;
        device.pid_info = pid_info;
        device.bcr = entry.bcr;
        device.dcr = entry.dcr;
        device.event_mask = 0;
        devices_.emplace(entry.address, std::move(device));
    }
    return complete(std::move(issues));
}

Verdict Auditor::observeHotJoin(const HotJoinEvent& event) {
    std::vector<Issue> issues;
    if (event.header_address != kHotJoinAddress) {
        issues.push_back(makeIssue(
            event.sequence, IssueCode::MalformedFrame, event.header_address, 0,
            "Hot-Join header must be reserved address 0x02"));
    }
    if (policy_.validate_parity && !event.header_parity_valid) {
        issues.push_back(makeIssue(
            event.sequence, IssueCode::ParityError, event.header_address, 0,
            "Hot-Join header parity check failed"));
    }
    if (!hot_join_enabled_) {
        issues.push_back(makeIssue(
            event.sequence, IssueCode::HotJoinDisabled, kHotJoinAddress, 0,
            "Hot-Join is masked by DISEC ENHJ or bus initialization state"));
    }
    if (event.claimed_address != 0) {
        if (policy_.validate_address_reservation && isReservedAddress(event.claimed_address)) {
            issues.push_back(makeIssue(
                event.sequence, IssueCode::ReservedAddress, event.claimed_address, 0,
                "Hot-Join claimed address is reserved"));
        }
        if (event.claimed_address_parity_byte != 0) {
            std::uint8_t decoded = 0;
            if (policy_.validate_parity &&
                (!decodeParityEncodedAddress(event.claimed_address_parity_byte, decoded) ||
                 decoded != event.claimed_address)) {
                issues.push_back(makeIssue(
                    event.sequence, IssueCode::ParityError, event.claimed_address, 0,
                    "Hot-Join claimed address parity is invalid"));
            }
        } else if (policy_.validate_parity && !event.claimed_address_parity_valid) {
            issues.push_back(makeIssue(
                event.sequence, IssueCode::ParityError, event.claimed_address, 0,
                "Hot-Join claimed address parity check failed"));
        }
        if (devices_.find(event.claimed_address) != devices_.end()) {
            issues.push_back(makeIssue(
                event.sequence, IssueCode::HotJoinAddressConflict, event.claimed_address, 0,
                "Hot-Join attempt would preempt an allocated address"));
        }
    }
    if (event.claimed_provisional_id != 0) {
        if (policy_.enforce_pid_allowlist && !isTrustedPid(event.claimed_provisional_id)) {
            issues.push_back(makeIssue(
                event.sequence, IssueCode::PidNotWhitelisted, event.header_address,
                event.claimed_provisional_id,
                "Hot-Join Provisional ID is not whitelisted"));
        }
        for (const auto& bound : devices_) {
            if (bound.second.provisional_id == event.claimed_provisional_id) {
                issues.push_back(makeIssue(
                    event.sequence, IssueCode::PidAlreadyBound, event.header_address,
                    event.claimed_provisional_id,
                    "Hot-Join reuses an already bound Provisional ID"));
                break;
            }
        }
    }
    return complete(std::move(issues));
}

Verdict Auditor::observeIbi(const IbiEvent& event) {
    std::vector<Issue> issues;
    if (event.source_address > 0x7FU || isReservedAddress(event.source_address)) {
        issues.push_back(makeIssue(
            event.sequence, IssueCode::ReservedAddress, event.source_address, 0,
            "IBI source address is reserved or is a special header"));
    }
    if (policy_.validate_parity && !event.address_parity_valid) {
        issues.push_back(makeIssue(
            event.sequence, IssueCode::ParityError, event.source_address, 0,
            "IBI address parity check failed"));
    }

    DeviceRecord* device = findDeviceMutable(event.source_address);
    if (device == nullptr) {
        issues.push_back(makeIssue(
            event.sequence, IssueCode::IbiUnknownDevice, event.source_address, 0,
            "IBI source is not present in dynamic address table"));
    } else if ((device->event_mask & kEventInterrupt) == 0) {
        issues.push_back(makeIssue(
            event.sequence, IssueCode::IbiDisabled, event.source_address,
            device->provisional_id,
            "IBI received while ENINT is cleared by DISEC"));
    }

    std::deque<std::uint64_t>& window = ibi_windows_[event.source_address];
    window.push_back(event.sequence);
    while (!window.empty() && event.sequence - window.front() > policy_.ibi_window_sequence_span) {
        window.pop_front();
    }
    if (window.size() > static_cast<std::size_t>(policy_.ibi_flood_threshold)) {
        issues.push_back(makeIssue(
            event.sequence, IssueCode::IbiFlood, event.source_address,
            device == nullptr ? 0 : device->provisional_id,
            "IBI rate exceeds configured flood threshold"));
    }

    if (issues.empty() && device != nullptr && (device->event_mask & kEventInterrupt) != 0) {
        ++device->accepted_ibi_count;
        device->last_ibi_sequence = event.sequence;
    }
    return complete(std::move(issues));
}

std::uint64_t Auditor::mintToken(std::uint8_t address, std::uint64_t sequence) {
    const std::uint64_t token = next_token_++;
    handoff_tokens_.emplace(token, TokenRecord{address, false, sequence});
    return token;
}

HandoffAuthorization Auditor::requestHandoff(const HandoffRequestEvent& event) {
    std::vector<Issue> issues;
    DeviceRecord* device = findDeviceMutable(event.address);
    std::uint64_t token = 0;

    if (device == nullptr) {
        issues.push_back(makeIssue(
            event.sequence, IssueCode::HandoffRequestUnknownDevice, event.address, 0,
            "controller role request comes from an unbound address"));
    } else {
        if (controllerRoleFromBcr(device->bcr) != kControllerRoleSecondary) {
            issues.push_back(makeIssue(
                event.sequence, IssueCode::BcrRoleInvalid, event.address,
                device->provisional_id,
                "BCR[7:6] is not 0b10 secondary controller"));
        }
        if (policy_.enforce_secondary_acl && !isSecondaryAclAllowed(*device)) {
            issues.push_back(makeIssue(
                event.sequence, IssueCode::SecondaryAclDenied, event.address,
                device->provisional_id,
                "secondary controller is not on handoff ACL"));
        }
        if ((device->event_mask & kEventCommandRequest) == 0) {
            issues.push_back(makeIssue(
                event.sequence, IssueCode::ControllerRequestDisabled, event.address,
                device->provisional_id,
                "controller role request is masked by ENCR/DISEC"));
        }
    }

    Verdict verdict = complete(std::move(issues));
    if (verdict.accepted) {
        if (event.token_hint != 0 &&
            handoff_tokens_.find(event.token_hint) == handoff_tokens_.end()) {
            token = event.token_hint;
            handoff_tokens_.emplace(token, TokenRecord{event.address, false, event.sequence});
        } else {
            token = mintToken(event.address, event.sequence);
        }
    }
    return HandoffAuthorization{std::move(verdict), token, event.address};
}

Verdict Auditor::processGetAcccr(const HandoffResponseEvent& event) {
    std::vector<Issue> issues;
    std::uint8_t response_address = 0;
    bool parity_ok = true;

    if (policy_.validate_parity) {
        parity_ok = decodeParityEncodedAddress(event.acccr_byte, response_address);
        if (!parity_ok) {
            issues.push_back(makeIssue(
                event.sequence, IssueCode::HandoffParityError, event.target_address, 0,
                "GETACCCR response byte does not satisfy odd parity"));
        }
    } else {
        response_address = static_cast<std::uint8_t>(event.acccr_byte >> 1);
    }

    if (isReservedAddress(response_address)) {
        issues.push_back(makeIssue(
            event.sequence, IssueCode::ReservedAddress, response_address, 0,
            "GETACCCR response address is reserved"));
    }

    DeviceRecord* candidate = findDeviceMutable(event.target_address);
    if (candidate == nullptr) {
        issues.push_back(makeIssue(
            event.sequence, IssueCode::HandoffTargetUnknown, event.target_address, 0,
            "GETACCCR target is not bound"));
    } else {
        if (controllerRoleFromBcr(candidate->bcr) != kControllerRoleSecondary) {
            issues.push_back(makeIssue(
                event.sequence, IssueCode::BcrRoleInvalid, event.target_address,
                candidate->provisional_id,
                "candidate BCR[7:6] is not 0b10"));
        }
        if (policy_.enforce_secondary_acl && !isSecondaryAclAllowed(*candidate)) {
            issues.push_back(makeIssue(
                event.sequence, IssueCode::SecondaryAclDenied, event.target_address,
                candidate->provisional_id,
                "candidate is not on secondary controller ACL"));
        }
    }

    if (parity_ok && candidate != nullptr && response_address != event.target_address) {
        issues.push_back(makeIssue(
            event.sequence, IssueCode::HandoffAddressMismatch, event.target_address,
            candidate->provisional_id,
            "GETACCCR response address differs from CCC target address"));
    }

    TokenRecord* token_record = nullptr;
    if (event.token != 0) {
        auto token_iterator = handoff_tokens_.find(event.token);
        if (token_iterator == handoff_tokens_.end()) {
            issues.push_back(makeIssue(
                event.sequence, IssueCode::HandoffTokenUnknown, event.target_address, 0,
                "handoff correlation token is unknown"));
        } else {
            token_record = &token_iterator->second;
            if (token_record->used) {
                issues.push_back(makeIssue(
                    event.sequence, IssueCode::HandoffTokenReplay, event.target_address, 0,
                    "old handoff token was already consumed"));
            } else if (token_record->address != event.target_address) {
                issues.push_back(makeIssue(
                    event.sequence, IssueCode::HandoffAddressMismatch, event.target_address, 0,
                    "handoff token is bound to a different address"));
            }
        }
    }

    if (!issues.empty()) {
        return complete(std::move(issues));
    }

    if (token_record != nullptr) {
        token_record->used = true;
    }
    active_controller_address_ = response_address;
    ++handoff_count_;
    for (auto& entry : devices_) {
        entry.second.active_controller = (entry.first == response_address);
    }
    return complete({});
}

Verdict Auditor::observeGetAcccr(const HandoffResponseEvent& event) {
    return processGetAcccr(event);
}

Verdict Auditor::observeCcc(const CccTransaction& transaction) {
    if (transaction.address > 0x7FU) {
        return complete({makeIssue(
            transaction.sequence, IssueCode::MalformedFrame, transaction.address, 0,
            "CCC header address is not a 7-bit address")});
    }

    std::vector<Issue> parity_issues;
    Verdict parity_verdict = validateWriteParity(transaction, parity_issues);
    if (!parity_verdict.accepted) {
        return complete(std::move(parity_issues));
    }

    switch (transaction.ccc) {
    case CCC_RSTDAA:
        if (transaction.address != kBroadcastAddress || !transaction.payload.empty()) {
            return complete({makeIssue(
                transaction.sequence, IssueCode::RoutingError, transaction.address, 0,
                "RSTDAA must be a payload-free broadcast CCC")});
        }
        resetBindings(transaction.sequence);
        return complete({});
    case CCC_ENEC:
    case CCC_ENEC_DIRECT:
        return processEventControl(transaction, true);
    case CCC_DISEC:
    case CCC_DISEC_DIRECT:
        return processEventControl(transaction, false);
    case CCC_ENTDAA:
        return processEntdaaCcc(transaction);
    case CCC_DEFTGTS:
        return processDefTgts(transaction);
    case CCC_SETDASA:
        return processAddressCcc(transaction, true);
    case CCC_SETNEWDA:
        return processAddressCcc(transaction, false);
    case CCC_GETACCCR: {
        if (transaction.payload.size() != 1U) {
            return complete({makeIssue(
                transaction.sequence, IssueCode::MalformedFrame, transaction.address, 0,
                "GETACCCR requires one ACCCR response byte")});
        }
        HandoffResponseEvent response;
        response.sequence = transaction.sequence;
        response.target_address = transaction.address;
        response.acccr_byte = transaction.payload[0];
        response.token = transaction.handoff_token;
        return processGetAcccr(response);
    }
    default:
        return complete({});
    }
}

std::vector<Verdict> Auditor::processCccStream(const std::vector<CccTransaction>& transactions) {
    std::vector<Verdict> verdicts;
    verdicts.reserve(transactions.size());
    for (const CccTransaction& transaction : transactions) {
        verdicts.push_back(observeCcc(transaction));
    }
    return verdicts;
}

} // namespace i3c_audit
