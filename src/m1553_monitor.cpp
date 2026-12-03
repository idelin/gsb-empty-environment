#include "m1553/m1553_monitor.hpp"

#include <algorithm>
#include <utility>

namespace m1553 {

namespace {

int popcount16(uint16_t value) {
    int count = 0;
    while (value != 0) {
        count += static_cast<int>(value & 1U);
        value = static_cast<uint16_t>(value >> 1);
    }
    return count;
}

bool expectedTransmitBit(uint8_t mode_code, bool& transmit) {
    if (mode_code <= 15) {
        transmit = true;
        return true;
    }
    if (mode_code == 17 || mode_code == 20 || mode_code == 21) {
        transmit = false;
        return true;
    }
    if (mode_code == 16 || mode_code == 18 || mode_code == 19) {
        transmit = true;
        return true;
    }
    return false;
}

Finding makeFinding(FindingCode code, Severity severity, BusChannel bus,
                    uint64_t timestamp_ns, uint8_t rt_address,
                    uint8_t mode_code, uint32_t expected_value,
                    uint32_t actual_value, uint64_t gap_ns,
                    std::string message) {
    Finding finding;
    finding.code = code;
    finding.severity = severity;
    finding.bus = bus;
    finding.timestamp_ns = timestamp_ns;
    finding.rt_address = rt_address;
    finding.mode_code = mode_code;
    finding.expected_value = expected_value;
    finding.actual_value = actual_value;
    finding.gap_ns = gap_ns;
    finding.message = std::move(message);
    return finding;
}

} // namespace

const char* busChannelName(BusChannel bus) {
    return bus == BusChannel::B ? "B" : "A";
}

const ModeCodeInfo* describeModeCode(uint8_t mode_code) {
    static const ModeCodeInfo table[32] = {
        {0, "Dynamic Bus Control", false, ModeDirectionRule::NoDataTransmitBitOne, true},
        {1, "Synchronize", false, ModeDirectionRule::NoDataTransmitBitOne, false},
        {2, "Transmit Status Word", false, ModeDirectionRule::NoDataTransmitBitOne, false},
        {3, "Initiate Self-Test", false, ModeDirectionRule::NoDataTransmitBitOne, false},
        {4, "Transmitter Shutdown", false, ModeDirectionRule::NoDataTransmitBitOne, true},
        {5, "Override Transmitter Shutdown", false, ModeDirectionRule::NoDataTransmitBitOne, false},
        {6, "Inhibit Terminal Flag", false, ModeDirectionRule::NoDataTransmitBitOne, true},
        {7, "Override Inhibit Terminal Flag", false, ModeDirectionRule::NoDataTransmitBitOne, false},
        {8, "Reset Remote Terminal", false, ModeDirectionRule::NoDataTransmitBitOne, true},
        {9, "Reserved Mode Code 9", false, ModeDirectionRule::NoDataTransmitBitOne, false},
        {10, "Reserved Mode Code 10", false, ModeDirectionRule::NoDataTransmitBitOne, false},
        {11, "Reserved Mode Code 11", false, ModeDirectionRule::NoDataTransmitBitOne, false},
        {12, "Reserved Mode Code 12", false, ModeDirectionRule::NoDataTransmitBitOne, false},
        {13, "Reserved Mode Code 13", false, ModeDirectionRule::NoDataTransmitBitOne, false},
        {14, "Reserved Mode Code 14", false, ModeDirectionRule::NoDataTransmitBitOne, false},
        {15, "Reserved Mode Code 15", false, ModeDirectionRule::NoDataTransmitBitOne, false},
        {16, "Transmit Vector Word", true, ModeDirectionRule::DataReadTransmitBitOne, false},
        {17, "Synchronize With Data Word", true, ModeDirectionRule::DataWriteReceiveBitZero, false},
        {18, "Transmit Last Command Word", true, ModeDirectionRule::DataReadTransmitBitOne, false},
        {19, "Transmit BIT Word", true, ModeDirectionRule::DataReadTransmitBitOne, false},
        {20, "Selected Transmitter Shutdown", true, ModeDirectionRule::DataWriteReceiveBitZero, false},
        {21, "Override Selected Transmitter Shutdown", true, ModeDirectionRule::DataWriteReceiveBitZero, false},
        {22, "Reserved Mode Code 22", true, ModeDirectionRule::Reserved, false},
        {23, "Reserved Mode Code 23", true, ModeDirectionRule::Reserved, false},
        {24, "Reserved Mode Code 24", true, ModeDirectionRule::Reserved, false},
        {25, "Reserved Mode Code 25", true, ModeDirectionRule::Reserved, false},
        {26, "Reserved Mode Code 26", true, ModeDirectionRule::Reserved, false},
        {27, "Reserved Mode Code 27", true, ModeDirectionRule::Reserved, false},
        {28, "Reserved Mode Code 28", true, ModeDirectionRule::Reserved, false},
        {29, "Reserved Mode Code 29", true, ModeDirectionRule::Reserved, false},
        {30, "Reserved Mode Code 30", true, ModeDirectionRule::Reserved, false},
        {31, "Reserved Mode Code 31", true, ModeDirectionRule::Reserved, false},
    };
    return mode_code < 32 ? &table[mode_code] : nullptr;
}

uint8_t normalizedWordCount(uint8_t count_field) {
    return count_field == 0 ? 32U : count_field;
}

uint32_t encodeOddParityWord(uint8_t sync_bits, uint16_t payload) {
    const uint8_t parity_bit = (popcount16(payload) % 2 == 0) ? 1U : 0U;
    return (static_cast<uint32_t>(sync_bits & 0x07U) << 17) |
           (static_cast<uint32_t>(payload) << 1) |
           static_cast<uint32_t>(parity_bit);
}

uint32_t encodeCommandWord(uint8_t rt_address, bool transmit,
                          uint8_t subaddress, uint8_t count_or_mode,
                          SyncEncoding encoding) {
    const uint8_t sync = encoding == SyncEncoding::FieldPattern
                             ? kSyncCommandStatusField
                             : kSyncCommandStatusWaveform;
    const uint16_t payload = static_cast<uint16_t>(
        (static_cast<uint16_t>(rt_address & 0x1FU) << 11) |
        (transmit ? static_cast<uint16_t>(1U << 10) : 0U) |
        (static_cast<uint16_t>(subaddress & 0x1FU) << 5) |
        (count_or_mode & 0x1FU));
    return encodeOddParityWord(sync, payload);
}

uint32_t encodeStatusWord(uint8_t rt_address, uint16_t status_flags,
                         SyncEncoding encoding) {
    const uint8_t sync = encoding == SyncEncoding::FieldPattern
                             ? kSyncCommandStatusField
                             : kSyncCommandStatusWaveform;
    const uint16_t payload = static_cast<uint16_t>(
        (static_cast<uint16_t>(rt_address & 0x1FU) << 11) |
        (status_flags & 0x07FFU));
    return encodeOddParityWord(sync, payload);
}

uint32_t encodeDataWord(uint16_t data_payload, SyncEncoding encoding) {
    (void)encoding;
    return encodeOddParityWord(kSyncDataPattern, data_payload);
}

uint32_t corruptParityBit(uint32_t raw_word) {
    return raw_word ^ 0x00000001U;
}

DecodedWord decodeWord(uint32_t raw_word, uint64_t timestamp_ns,
                       BusChannel bus, DecodeOptions options) {
    DecodedWord decoded;
    decoded.raw = raw_word & kTwentyBitMask;
    decoded.input_is_twenty_bit = (raw_word == decoded.raw);
    decoded.timestamp_ns = timestamp_ns;
    decoded.bus = bus;

    decoded.sync_bits = static_cast<uint8_t>((decoded.raw >> 17) & 0x07U);
    decoded.payload = static_cast<uint16_t>((decoded.raw >> 1) & 0xFFFFU);
    decoded.parity_bit = static_cast<uint8_t>(decoded.raw & 0x01U);
    decoded.parity_valid =
        ((popcount16(decoded.payload) + decoded.parity_bit) & 1) == 1;
    decoded.parity = decoded.parity_valid ? ParityStatus::Valid
                                           : ParityStatus::Invalid;

    const uint8_t command_status_sync =
        options.sync_encoding == SyncEncoding::FieldPattern
            ? kSyncCommandStatusField
            : kSyncCommandStatusWaveform;

    if (decoded.sync_bits == kSyncDataPattern) {
        decoded.sync_kind = SyncKind::Data;
        decoded.word_class = WordClass::Data;
    } else if (decoded.sync_bits == command_status_sync) {
        decoded.sync_kind = SyncKind::CommandStatus;
        decoded.word_class = options.forced_class;

        decoded.rt_address = static_cast<uint8_t>(decoded.payload >> 11);
        decoded.transmit = ((decoded.payload >> 10) & 0x01U) != 0;
        decoded.subaddress =
            static_cast<uint8_t>((decoded.payload >> 5) & 0x1FU);
        decoded.count_or_mode =
            static_cast<uint8_t>(decoded.payload & 0x1FU);
        decoded.mode_command =
            decoded.subaddress == 0x00U || decoded.subaddress == 0x1FU;
        decoded.mode_code = decoded.count_or_mode;
        decoded.declared_word_count =
            decoded.mode_command ? 0U
                                 : normalizedWordCount(decoded.count_or_mode);

        decoded.status_rt_address = decoded.rt_address;
        decoded.status_flags =
            static_cast<uint16_t>(decoded.payload & 0x07FFU);
        decoded.message_error =
            (decoded.status_flags & static_cast<uint16_t>(1U << 10)) != 0;
        decoded.instrumentation =
            (decoded.status_flags & static_cast<uint16_t>(1U << 9)) != 0;
        decoded.service_request =
            (decoded.status_flags & static_cast<uint16_t>(1U << 8)) != 0;
        decoded.broadcast_command_received =
            (decoded.status_flags & static_cast<uint16_t>(1U << 4)) != 0;
        decoded.busy =
            (decoded.status_flags & static_cast<uint16_t>(1U << 3)) != 0;
        decoded.subsystem_flag =
            (decoded.status_flags & static_cast<uint16_t>(1U << 2)) != 0;
        decoded.dynamic_bus_control_acceptance =
            (decoded.status_flags & static_cast<uint16_t>(1U << 1)) != 0;
        decoded.terminal_flag =
            (decoded.status_flags & static_cast<uint16_t>(1U << 0)) != 0;
    }

    return decoded;
}

DecodedWord decodeWord(const TimedWord& word, DecodeOptions options) {
    return decodeWord(word.raw, word.timestamp_ns, word.bus, options);
}

DecodedWord decodeCommandWord(uint32_t raw_word, uint64_t timestamp_ns,
                               BusChannel bus, DecodeOptions options) {
    options.forced_class = WordClass::Command;
    return decodeWord(raw_word, timestamp_ns, bus, options);
}

DecodedWord decodeStatusWord(uint32_t raw_word, uint64_t timestamp_ns,
                             BusChannel bus, DecodeOptions options) {
    options.forced_class = WordClass::Status;
    return decodeWord(raw_word, timestamp_ns, bus, options);
}

const char* findingCodeName(FindingCode code) {
    switch (code) {
    case FindingCode::None: return "None";
    case FindingCode::WordOutsideTwentyBits: return "WordOutsideTwentyBits";
    case FindingCode::InvalidSyncHeader: return "InvalidSyncHeader";
    case FindingCode::ParityTamper: return "ParityTamper";
    case FindingCode::SubaddressNotAllowed: return "SubaddressNotAllowed";
    case FindingCode::ModeCodeNotAllowed: return "ModeCodeNotAllowed";
    case FindingCode::UnauthorizedHighRiskMode: return "UnauthorizedHighRiskMode";
    case FindingCode::ModeDirectionViolation: return "ModeDirectionViolation";
    case FindingCode::RtToRtCommandOrder: return "RtToRtCommandOrder";
    case FindingCode::RtToRtAddressMismatch: return "RtToRtAddressMismatch";
    case FindingCode::RtToRtCountMismatch: return "RtToRtCountMismatch";
    case FindingCode::DataWordCountMismatch: return "DataWordCountMismatch";
    case FindingCode::StatusAddressMismatch: return "StatusAddressMismatch";
    case FindingCode::UnsolicitedStatusWord: return "UnsolicitedStatusWord";
    case FindingCode::BroadcastStatusResponse: return "BroadcastStatusResponse";
    case FindingCode::ResponseGapTooShort: return "ResponseGapTooShort";
    case FindingCode::ResponseGapTooLong: return "ResponseGapTooLong";
    case FindingCode::DynamicBusControlAcceptance:
        return "DynamicBusControlAcceptance";
    case FindingCode::UnexpectedWordSequence: return "UnexpectedWordSequence";
    case FindingCode::TransactionIncomplete: return "TransactionIncomplete";
    }
    return "Unknown";
}

const char* severityName(Severity severity) {
    switch (severity) {
    case Severity::Info: return "Info";
    case Severity::Warning: return "Warning";
    case Severity::Critical: return "Critical";
    }
    return "Unknown";
}

const char* transactionKindName(TransactionKind kind) {
    switch (kind) {
    case TransactionKind::Unknown: return "Unknown";
    case TransactionKind::BcToRtReceive: return "BcToRtReceive";
    case TransactionKind::RtToBcTransmit: return "RtToBcTransmit";
    case TransactionKind::RtToRt: return "RtToRt";
    case TransactionKind::ModeCommandWithoutData: return "ModeCommandWithoutData";
    case TransactionKind::ModeCommandWithData: return "ModeCommandWithData";
    case TransactionKind::BroadcastBcToRt: return "BroadcastBcToRt";
    case TransactionKind::BroadcastModeWithoutData:
        return "BroadcastModeWithoutData";
    case TransactionKind::BroadcastModeWithData:
        return "BroadcastModeWithData";
    }
    return "Unknown";
}

SecurityPolicy SecurityPolicy::monitoringDefaults() {
    SecurityPolicy policy;
    policy.allowed_subaddresses.clear();
    for (uint8_t subaddress = 1; subaddress <= 30; ++subaddress) {
        policy.allowed_subaddresses.insert(subaddress);
    }
    for (uint8_t mode_code = 0; mode_code < 32; ++mode_code) {
        if (policy.high_risk_mode_codes.find(mode_code) ==
            policy.high_risk_mode_codes.end()) {
            policy.allowed_mode_codes.insert(mode_code);
        }
    }
    return policy;
}

SecurityPolicy& SecurityPolicy::allowSubaddress(uint8_t subaddress) {
    allowed_subaddresses.insert(subaddress);
    return *this;
}

SecurityPolicy& SecurityPolicy::allowRtSubaddress(uint8_t rt_address,
                                                   uint8_t subaddress) {
    allowed_rt_subaddresses[rt_address].insert(subaddress);
    return *this;
}

SecurityPolicy& SecurityPolicy::allowAllNormalSubaddresses() {
    for (uint8_t subaddress = 1; subaddress <= 30; ++subaddress) {
        allowed_subaddresses.insert(subaddress);
    }
    return *this;
}

SecurityPolicy& SecurityPolicy::allowModeCode(uint8_t mode_code) {
    allowed_mode_codes.insert(mode_code);
    return *this;
}

SecurityPolicy& SecurityPolicy::allowModeCodes(
    const std::vector<uint8_t>& codes) {
    for (uint8_t code : codes) {
        allowed_mode_codes.insert(code);
    }
    return *this;
}

struct BusSecurityMonitor::PendingTransaction {
    enum class Stage {
        Idle,
        ReceiveCommandMaybeRtRt,
        ReceiveData,
        WaitStatusAfterData,
        WaitStatusBeforeData,
        WaitDataAfterStatus,
        RtRtWaitSourceStatus,
        RtRtWaitData,
        RtRtWaitReceiverStatus,
        BroadcastWaitData,
        BroadcastGuard,
        Finished,
    };

    uint64_t id = 0;
    BusChannel bus = BusChannel::A;
    TransactionKind kind = TransactionKind::Unknown;
    Stage stage = Stage::Idle;

    uint64_t start_timestamp_ns = 0;
    uint64_t last_timestamp_ns = 0;
    uint64_t anchor_timestamp_ns = 0;

    uint8_t primary_rt = 0;
    uint8_t secondary_rt = 0xFF;
    uint8_t subaddress = 0;
    uint8_t declared_count = 0;
    uint8_t second_declared_count = 0;
    uint8_t expected_data_words = 0;
    uint8_t expected_status_words = 1;

    bool broadcast = false;
    bool complete = false;
    bool broadcast_illegal_status = false;

    DecodedWord first_command{};
    DecodedWord second_command{};
    std::vector<DecodedWord> data_words;
    std::vector<DecodedWord> status_words;
    std::vector<FindingCode> finding_codes;
};

namespace {

void recordTransactionFinding(std::vector<Finding>& findings,
                              BusSecurityMonitor::PendingTransaction& transaction,
                              Finding finding) {
    finding.transaction_id = transaction.id;
    transaction.finding_codes.push_back(finding.code);
    findings.push_back(std::move(finding));
}

} // namespace

BusSecurityMonitor::BusSecurityMonitor(SecurityPolicy policy)
    : policy_(std::move(policy)) {}

BusSecurityMonitor::~BusSecurityMonitor() = default;

BusSecurityMonitor::BusSession& BusSecurityMonitor::session(
    BusChannel bus) {
    return sessions_[bus == BusChannel::B ? 1U : 0U];
}

void BusSecurityMonitor::addFinding(Finding finding) {
    findings_.push_back(std::move(finding));
}

bool BusSecurityMonitor::subaddressAllowed(uint8_t subaddress) const {
    return !policy_.enforce_subaddress_whitelist ||
           policy_.allowed_subaddresses.find(subaddress) !=
               policy_.allowed_subaddresses.end();
}

bool BusSecurityMonitor::subaddressAllowedForRt(
    uint8_t rt_address, uint8_t subaddress) const {
    const auto per_rt = policy_.allowed_rt_subaddresses.find(rt_address);
    if (per_rt != policy_.allowed_rt_subaddresses.end()) {
        return per_rt->second.find(subaddress) != per_rt->second.end();
    }
    return subaddressAllowed(subaddress);
}

bool BusSecurityMonitor::modeAllowed(uint8_t mode_code) const {
    return !policy_.enforce_mode_allowlist ||
           policy_.allowed_mode_codes.find(mode_code) !=
               policy_.allowed_mode_codes.end();
}

void BusSecurityMonitor::emitWordFindings(const DecodedWord& decoded) {
    if (!decoded.input_is_twenty_bit) {
        addFinding(makeFinding(
            FindingCode::WordOutsideTwentyBits, Severity::Warning, decoded.bus,
            decoded.timestamp_ns, 0xFF, 0xFF, 20, 0, 0,
            "Raw word contains bits outside the 20-bit MIL-STD-1553 frame"));
    }

    if (decoded.sync_kind == SyncKind::Invalid) {
        addFinding(makeFinding(
            FindingCode::InvalidSyncHeader, Severity::Warning, decoded.bus,
            decoded.timestamp_ns, 0xFF, 0xFF, kSyncCommandStatusWaveform,
            decoded.sync_bits, 0, "Invalid 3-bit synchronization header"));
    }

    if (policy_.report_parity_tampering && !decoded.parity_valid) {
        addFinding(makeFinding(
            FindingCode::ParityTamper, Severity::Critical, decoded.bus,
            decoded.timestamp_ns, 0xFF, 0xFF, 1, decoded.parity_bit, 0,
            "Odd parity check failed for the 16-bit payload"));
    }
}

void BusSecurityMonitor::auditCommandPolicy(
    const TimedWord& word, const DecodedWord& command,
    PendingTransaction& transaction) {
    if (command.mode_command) {
        const uint8_t mode_code = command.mode_code;
        bool expected_transmit = false;
        if (expectedTransmitBit(mode_code, expected_transmit) &&
            policy_.enforce_mode_direction &&
            expected_transmit != command.transmit) {
            recordTransactionFinding(
                findings_, transaction,
                makeFinding(FindingCode::ModeDirectionViolation,
                             Severity::Warning, word.bus, word.timestamp_ns,
                             command.rt_address, mode_code,
                             expected_transmit ? 1U : 0U,
                             command.transmit ? 1U : 0U, 0,
                             "Mode command T/R bit does not match the "
                             "MIL-STD-1553B mode-code direction table"));
        }

        const bool high_risk =
            policy_.high_risk_mode_codes.find(mode_code) !=
            policy_.high_risk_mode_codes.end();
        const bool explicitly_authorized =
            policy_.allowed_mode_codes.find(mode_code) !=
            policy_.allowed_mode_codes.end();

        if (high_risk && !explicitly_authorized) {
            const ModeCodeInfo* info = describeModeCode(mode_code);
            const std::string name =
                info != nullptr ? info->name : "High-risk mode";
            recordTransactionFinding(
                findings_, transaction,
                makeFinding(FindingCode::UnauthorizedHighRiskMode,
                             Severity::Critical, word.bus, word.timestamp_ns,
                             command.rt_address, mode_code, 1, 0, 0,
                             "Unauthorized high-risk mode command: " + name));
        } else if (policy_.enforce_mode_allowlist && !modeAllowed(mode_code)) {
            recordTransactionFinding(
                findings_, transaction,
                makeFinding(FindingCode::ModeCodeNotAllowed, Severity::Warning,
                             word.bus, word.timestamp_ns, command.rt_address,
                             mode_code, 1, 0, 0,
                             "Mode code is not present in the caller policy"));
        }
        return;
    }

    if (policy_.enforce_subaddress_whitelist &&
        !subaddressAllowedForRt(command.rt_address, command.subaddress)) {
        recordTransactionFinding(
            findings_, transaction,
            makeFinding(FindingCode::SubaddressNotAllowed, Severity::Warning,
                         word.bus, word.timestamp_ns, command.rt_address, 0xFF,
                         command.subaddress, 0, 0,
                         "Command subaddress is not in the RT whitelist"));
    }

    if (command.rt_address == 31 && command.transmit) {
        recordTransactionFinding(
            findings_, transaction,
            makeFinding(FindingCode::UnexpectedWordSequence, Severity::Warning,
                         word.bus, word.timestamp_ns, 31, 0xFF, 0, 0, 0,
                         "Broadcast address 31 cannot use a normal RT "
                         "transmit direction"));
    }
}

void BusSecurityMonitor::addTimingFinding(PendingTransaction& transaction,
                                            const DecodedWord& status,
                                            uint64_t gap_ns) {
    if (!policy_.enforce_response_timing) {
        return;
    }

    if (gap_ns < policy_.min_response_gap_ns) {
        recordTransactionFinding(
            findings_, transaction,
            makeFinding(FindingCode::ResponseGapTooShort, Severity::Warning,
                         status.bus, status.timestamp_ns,
                         status.status_rt_address, 0xFF,
                         policy_.min_response_gap_ns, gap_ns, gap_ns,
                         "Status response arrived before the 4 microsecond "
                         "minimum gap"));
    } else if (gap_ns > policy_.max_response_gap_ns) {
        recordTransactionFinding(
            findings_, transaction,
            makeFinding(FindingCode::ResponseGapTooLong, Severity::Warning,
                         status.bus, status.timestamp_ns,
                         status.status_rt_address, 0xFF,
                         policy_.max_response_gap_ns, gap_ns, gap_ns,
                         "Status response arrived after the 12 microsecond "
                         "maximum gap"));
    }
}

void BusSecurityMonitor::startTransaction(const TimedWord& word,
                                         const DecodedWord& command) {
    auto& bus_session = session(word.bus);
    auto transaction = std::make_unique<PendingTransaction>();
    transaction->id = bus_session.next_transaction_id++;
    transaction->bus = word.bus;
    transaction->kind = TransactionKind::Unknown;
    transaction->stage = PendingTransaction::Stage::Idle;
    transaction->start_timestamp_ns = word.timestamp_ns;
    transaction->last_timestamp_ns = word.timestamp_ns;
    transaction->anchor_timestamp_ns = word.timestamp_ns;
    transaction->primary_rt = command.rt_address;
    transaction->subaddress = command.subaddress;
    transaction->broadcast = command.rt_address == 31;
    transaction->first_command = command;
    transaction->declared_count =
        command.mode_command ? 0U : normalizedWordCount(command.count_or_mode);

    bus_session.pending = std::move(transaction);
    PendingTransaction& current = *bus_session.pending;
    auditCommandPolicy(word, command, current);

    if (command.mode_command) {
        const bool requires_data = command.mode_code >= 16;
        current.expected_data_words = requires_data ? 1U : 0U;
        current.expected_status_words = current.broadcast ? 0U : 1U;

        if (current.broadcast) {
            current.kind = requires_data
                               ? TransactionKind::BroadcastModeWithData
                               : TransactionKind::BroadcastModeWithoutData;
            current.stage = requires_data
                                ? PendingTransaction::Stage::BroadcastWaitData
                                : PendingTransaction::Stage::BroadcastGuard;
        } else {
            current.kind = requires_data
                               ? TransactionKind::ModeCommandWithData
                               : TransactionKind::ModeCommandWithoutData;
            if (!requires_data) {
                current.stage = PendingTransaction::Stage::WaitStatusBeforeData;
            } else if (!command.transmit) {
                current.stage = PendingTransaction::Stage::ReceiveData;
            } else {
                current.stage =
                    PendingTransaction::Stage::WaitStatusBeforeData;
            }
        }
        return;
    }

    current.expected_data_words = current.declared_count;
    current.expected_status_words = current.broadcast ? 0U : 1U;

    if (current.broadcast) {
        current.kind = TransactionKind::BroadcastBcToRt;
        current.stage = PendingTransaction::Stage::BroadcastWaitData;
        return;
    }

    if (!command.transmit) {
        current.kind = TransactionKind::BcToRtReceive;
        current.stage =
            PendingTransaction::Stage::ReceiveCommandMaybeRtRt;
    } else {
        current.kind = TransactionKind::RtToBcTransmit;
        current.stage = PendingTransaction::Stage::WaitStatusBeforeData;
    }
}

void BusSecurityMonitor::handleCommand(const TimedWord& word,
                                       const DecodedWord& command) {
    auto& bus_session = session(word.bus);
    if (bus_session.pending != nullptr) {
        const bool broadcast_guard =
            bus_session.pending->broadcast &&
            bus_session.pending->stage ==
                PendingTransaction::Stage::BroadcastGuard;
        if (broadcast_guard) {
            completePending(bus_session, word.timestamp_ns, true);
        } else {
            abandonPending(bus_session, word.timestamp_ns,
                            FindingCode::UnexpectedWordSequence);
        }
    }
    startTransaction(word, command);
}

void BusSecurityMonitor::handleRtRtSecondCommand(
    const TimedWord& word, const DecodedWord& command) {
    auto& bus_session = session(word.bus);
    PendingTransaction& transaction = *bus_session.pending;

    transaction.second_command = command;
    transaction.last_timestamp_ns = word.timestamp_ns;
    transaction.secondary_rt = command.rt_address;
    transaction.second_declared_count =
        normalizedWordCount(command.count_or_mode);
    transaction.kind = TransactionKind::RtToRt;
    transaction.expected_data_words = transaction.declared_count;
    transaction.expected_status_words = 2;
    transaction.anchor_timestamp_ns = word.timestamp_ns;
    transaction.stage = PendingTransaction::Stage::RtRtWaitSourceStatus;

    if (command.mode_command || !command.transmit) {
        recordTransactionFinding(
            findings_, transaction,
            makeFinding(FindingCode::RtToRtCommandOrder, Severity::Critical,
                         word.bus, word.timestamp_ns, command.rt_address,
                         command.mode_code, 1, command.transmit ? 1U : 0U, 0,
                         "RT-to-RT requires a Receive Command followed by a "
                         "Transmit Command"));
    }

    if (command.rt_address == transaction.primary_rt) {
        recordTransactionFinding(
            findings_, transaction,
            makeFinding(FindingCode::RtToRtAddressMismatch, Severity::Critical,
                         word.bus, word.timestamp_ns, command.rt_address, 0xFF,
                         transaction.primary_rt, command.rt_address, 0,
                         "RT-to-RT receive and transmit RT addresses must "
                         "differ"));
    }

    if (transaction.second_declared_count != transaction.declared_count) {
        recordTransactionFinding(
            findings_, transaction,
            makeFinding(FindingCode::RtToRtCountMismatch, Severity::Critical,
                         word.bus, word.timestamp_ns, command.rt_address, 0xFF,
                         transaction.declared_count,
                         transaction.second_declared_count, 0,
                         "RT-to-RT receive and transmit commands declare "
                         "different data word counts"));
    }

    auditCommandPolicy(word, command, transaction);
}

void BusSecurityMonitor::handleData(const TimedWord& word,
                                    const DecodedWord& data) {
    auto& bus_session = session(word.bus);
    if (bus_session.pending == nullptr) {
        addFinding(makeFinding(
            FindingCode::UnexpectedWordSequence, Severity::Warning, word.bus,
            word.timestamp_ns, 0xFF, 0xFF, 0, 0, 0,
            "Data word received without an active command transaction"));
        return;
    }

    PendingTransaction& transaction = *bus_session.pending;
    transaction.data_words.push_back(data);
    transaction.last_timestamp_ns = word.timestamp_ns;
    transaction.anchor_timestamp_ns = word.timestamp_ns;

    switch (transaction.stage) {
    case PendingTransaction::Stage::ReceiveCommandMaybeRtRt:
        transaction.stage = PendingTransaction::Stage::ReceiveData;
        if (transaction.data_words.size() >=
            transaction.expected_data_words) {
            transaction.stage =
                PendingTransaction::Stage::WaitStatusAfterData;
        }
        break;

    case PendingTransaction::Stage::ReceiveData:
        if (transaction.data_words.size() >=
            transaction.expected_data_words) {
            transaction.stage =
                PendingTransaction::Stage::WaitStatusAfterData;
        }
        break;

    case PendingTransaction::Stage::WaitDataAfterStatus:
        if (transaction.data_words.size() >=
            transaction.expected_data_words) {
            completePending(bus_session, word.timestamp_ns, true);
        }
        break;

    case PendingTransaction::Stage::RtRtWaitData:
        if (transaction.data_words.size() >=
            transaction.expected_data_words) {
            transaction.stage =
                PendingTransaction::Stage::RtRtWaitReceiverStatus;
        }
        break;

    case PendingTransaction::Stage::BroadcastWaitData:
        if (transaction.data_words.size() >=
            transaction.expected_data_words) {
            transaction.stage = PendingTransaction::Stage::BroadcastGuard;
        }
        break;

    default:
        recordTransactionFinding(
            findings_, transaction,
            makeFinding(FindingCode::UnexpectedWordSequence, Severity::Warning,
                         word.bus, word.timestamp_ns, transaction.primary_rt,
                         0xFF, transaction.expected_data_words,
                         static_cast<uint32_t>(transaction.data_words.size()), 0,
                         "Data word arrived outside the expected transaction "
                         "position"));
        break;
    }
}

void BusSecurityMonitor::handleStatus(const TimedWord& word,
                                       const DecodedWord& status) {
    auto& bus_session = session(word.bus);
    if (bus_session.pending == nullptr) {
        addFinding(makeFinding(
            FindingCode::UnsolicitedStatusWord, Severity::Warning, word.bus,
            word.timestamp_ns, status.status_rt_address, 0xFF, 0, 0, 0,
            "Status word received without an active command transaction"));
        return;
    }

    PendingTransaction& transaction = *bus_session.pending;
    transaction.status_words.push_back(status);
    transaction.last_timestamp_ns = word.timestamp_ns;

    if (policy_.report_dynamic_bus_control_acceptance &&
        status.dynamic_bus_control_acceptance) {
        recordTransactionFinding(
            findings_, transaction,
            makeFinding(FindingCode::DynamicBusControlAcceptance,
                         Severity::Critical, word.bus, word.timestamp_ns,
                         status.status_rt_address, 0, 1, 1, 0,
                         "Dynamic Bus Control Acceptance flag is set; possible "
                         "bus-controller takeover"));
    }

    const uint64_t gap_ns =
        status.timestamp_ns >= transaction.anchor_timestamp_ns
            ? status.timestamp_ns - transaction.anchor_timestamp_ns
            : 0;
    addTimingFinding(transaction, status, gap_ns);

    if (transaction.broadcast) {
        transaction.broadcast_illegal_status = true;
        recordTransactionFinding(
            findings_, transaction,
            makeFinding(FindingCode::BroadcastStatusResponse,
                         Severity::Critical, word.bus, word.timestamp_ns,
                         status.status_rt_address, 0xFF, 0, 1, gap_ns,
                         "Status word is forbidden after broadcast address 31"));
        completePending(bus_session, word.timestamp_ns, true);
        return;
    }

    if (transaction.kind == TransactionKind::RtToRt) {
        const uint8_t expected_rt =
            transaction.stage ==
                    PendingTransaction::Stage::RtRtWaitReceiverStatus
                ? transaction.primary_rt
                : transaction.secondary_rt;
        if (status.status_rt_address != expected_rt) {
            recordTransactionFinding(
                findings_, transaction,
                makeFinding(FindingCode::StatusAddressMismatch,
                             Severity::Critical, word.bus, word.timestamp_ns,
                             status.status_rt_address, 0xFF,
                             expected_rt,
                             status.status_rt_address, gap_ns,
                             "RT-to-RT status address does not match the RT "
                             "expected at this protocol position"));
        }
    } else if (status.status_rt_address != transaction.primary_rt) {
        recordTransactionFinding(
            findings_, transaction,
            makeFinding(FindingCode::StatusAddressMismatch, Severity::Critical,
                         word.bus, word.timestamp_ns,
                         status.status_rt_address, 0xFF,
                         transaction.primary_rt, status.status_rt_address,
                         gap_ns,
                         "Status word RT address does not match the addressed "
                         "RT"));
    }

    switch (transaction.stage) {
    case PendingTransaction::Stage::RtRtWaitSourceStatus:
        transaction.stage = PendingTransaction::Stage::RtRtWaitData;
        break;

    case PendingTransaction::Stage::WaitStatusAfterData:
        completePending(bus_session, word.timestamp_ns, true);
        break;

    case PendingTransaction::Stage::WaitStatusBeforeData:
        if (transaction.expected_data_words == 0) {
            completePending(bus_session, word.timestamp_ns, true);
        } else {
            transaction.stage =
                PendingTransaction::Stage::WaitDataAfterStatus;
        }
        break;

    case PendingTransaction::Stage::RtRtWaitReceiverStatus:
        if (transaction.status_words.size() >=
            transaction.expected_status_words) {
            completePending(bus_session, word.timestamp_ns, true);
        }
        break;

    case PendingTransaction::Stage::ReceiveData:
    case PendingTransaction::Stage::ReceiveCommandMaybeRtRt:
        recordTransactionFinding(
            findings_, transaction,
            makeFinding(FindingCode::UnexpectedWordSequence, Severity::Warning,
                         word.bus, word.timestamp_ns,
                         status.status_rt_address, 0xFF,
                         transaction.expected_data_words,
                         static_cast<uint32_t>(transaction.data_words.size()),
                         gap_ns,
                         "Status word arrived before all declared data words"));
        transaction.stage =
            PendingTransaction::Stage::WaitDataAfterStatus;
        break;

    case PendingTransaction::Stage::WaitDataAfterStatus:
        recordTransactionFinding(
            findings_, transaction,
            makeFinding(FindingCode::UnexpectedWordSequence, Severity::Warning,
                         word.bus, word.timestamp_ns,
                         status.status_rt_address, 0xFF,
                         transaction.expected_status_words,
                         static_cast<uint32_t>(transaction.status_words.size()),
                         gap_ns, "Unexpected additional status word"));
        break;

    default:
        recordTransactionFinding(
            findings_, transaction,
            makeFinding(FindingCode::UnexpectedWordSequence, Severity::Warning,
                         word.bus, word.timestamp_ns,
                         status.status_rt_address, 0xFF, 0, 0, gap_ns,
                         "Status word arrived in an unexpected state"));
        break;
    }
}

void BusSecurityMonitor::auditCompletedTransaction(
    PendingTransaction& transaction) {
    if (transaction.kind == TransactionKind::Unknown) {
        return;
    }

    if (transaction.data_words.size() != transaction.expected_data_words) {
        recordTransactionFinding(
            findings_, transaction,
            makeFinding(FindingCode::DataWordCountMismatch, Severity::Critical,
                         transaction.bus, transaction.last_timestamp_ns,
                         transaction.primary_rt, 0xFF,
                         transaction.expected_data_words,
                         static_cast<uint32_t>(transaction.data_words.size()),
                         0,
                         "Observed Data Word count does not match the Command "
                         "Word word-count field"));
    }

    if (transaction.expected_status_words > 0 &&
        transaction.status_words.size() != transaction.expected_status_words) {
        if (!transaction.complete) {
            recordTransactionFinding(
                findings_, transaction,
                makeFinding(FindingCode::TransactionIncomplete,
                             Severity::Warning, transaction.bus,
                             transaction.last_timestamp_ns,
                             transaction.primary_rt, 0xFF,
                             transaction.expected_status_words,
                             static_cast<uint32_t>(
                                 transaction.status_words.size()),
                             0, "Transaction ended before all expected status "
                                "words were observed"));
        } else if (transaction.status_words.size() >
                   transaction.expected_status_words) {
            recordTransactionFinding(
                findings_, transaction,
                makeFinding(FindingCode::UnexpectedWordSequence,
                             Severity::Warning, transaction.bus,
                             transaction.last_timestamp_ns,
                             transaction.primary_rt, 0xFF,
                             transaction.expected_status_words,
                             static_cast<uint32_t>(
                                 transaction.status_words.size()),
                             0, "More status words than expected"));
        }
    }

    if (!transaction.complete &&
        transaction.status_words.size() >= transaction.expected_status_words &&
        transaction.data_words.size() == transaction.expected_data_words) {
        recordTransactionFinding(
            findings_, transaction,
            makeFinding(FindingCode::TransactionIncomplete, Severity::Warning,
                         transaction.bus, transaction.last_timestamp_ns,
                         transaction.primary_rt, 0xFF, 1, 0, 0,
                         "Transaction was flushed before its canonical final "
                         "state"));
    }
}

void BusSecurityMonitor::completePending(BusSession& bus_session,
                                         uint64_t end_timestamp_ns,
                                         bool complete) {
    if (bus_session.pending == nullptr) {
        return;
    }

    PendingTransaction transaction = std::move(*bus_session.pending);
    bus_session.pending.reset();
    transaction.last_timestamp_ns = end_timestamp_ns;
    transaction.complete = complete;

    auditCompletedTransaction(transaction);

    TransactionRecord record;
    record.id = transaction.id;
    record.bus = transaction.bus;
    record.kind = transaction.kind;
    record.start_timestamp_ns = transaction.start_timestamp_ns;
    record.end_timestamp_ns = transaction.last_timestamp_ns;
    record.primary_rt = transaction.primary_rt;
    record.secondary_rt = transaction.secondary_rt;
    record.subaddress = transaction.subaddress;
    record.declared_words = transaction.declared_count;
    record.observed_data_words =
        static_cast<uint8_t>(transaction.data_words.size());
    record.observed_status_words =
        static_cast<uint8_t>(transaction.status_words.size());
    record.broadcast = transaction.broadcast;
    record.complete = transaction.complete;
    record.finding_codes = transaction.finding_codes;
    transactions_.push_back(std::move(record));
}

void BusSecurityMonitor::abandonPending(BusSession& bus_session,
                                        uint64_t timestamp_ns,
                                        FindingCode reason) {
    if (bus_session.pending == nullptr) {
        return;
    }

    PendingTransaction& transaction = *bus_session.pending;
    recordTransactionFinding(
        findings_, transaction,
        makeFinding(reason, Severity::Warning, transaction.bus, timestamp_ns,
                     transaction.primary_rt, 0xFF, 0, 0, 0,
                     "Active transaction was superseded by another command"));
    completePending(bus_session, timestamp_ns, false);
}

std::vector<Finding> BusSecurityMonitor::process(const TimedWord& word) {
    const std::size_t findings_before = findings_.size();

    DecodeOptions options;
    options.sync_encoding = policy_.sync_encoding;
    const DecodedWord decoded = decodeWord(word, options);
    emitWordFindings(decoded);

    BusSession& bus_session = session(word.bus);
    if (decoded.sync_kind == SyncKind::Data) {
        handleData(word, decoded);
    } else if (decoded.sync_kind == SyncKind::CommandStatus) {
        if (bus_session.pending != nullptr &&
            bus_session.pending->stage ==
                PendingTransaction::Stage::ReceiveCommandMaybeRtRt) {
            handleRtRtSecondCommand(word, decoded);
        } else if (bus_session.pending != nullptr) {
            handleStatus(word, decoded);
        } else {
            startTransaction(word, decoded);
        }
    }

    return std::vector<Finding>(findings_.begin() +
                                    static_cast<std::ptrdiff_t>(findings_before),
                                findings_.end());
}

std::vector<Finding> BusSecurityMonitor::process(
    const std::vector<TimedWord>& words) {
    std::vector<Finding> produced;
    for (const TimedWord& word : words) {
        std::vector<Finding> word_findings = process(word);
        produced.insert(produced.end(),
                        std::make_move_iterator(word_findings.begin()),
                        std::make_move_iterator(word_findings.end()));
    }
    return produced;
}

void BusSecurityMonitor::finish() {
    for (BusSession& bus_session : sessions_) {
        if (bus_session.pending == nullptr) {
            continue;
        }
        const bool broadcast_guard =
            bus_session.pending->broadcast &&
            bus_session.pending->stage ==
                PendingTransaction::Stage::BroadcastGuard;
        completePending(bus_session,
                        bus_session.pending->last_timestamp_ns,
                        broadcast_guard);
    }
}

const std::vector<Finding>& BusSecurityMonitor::findings() const {
    return findings_;
}

const std::vector<TransactionRecord>& BusSecurityMonitor::transactions() const {
    return transactions_;
}

const SecurityPolicy& BusSecurityMonitor::policy() const {
    return policy_;
}

AuditReport BusSecurityMonitor::report() const {
    return AuditReport{findings_, transactions_};
}

void BusSecurityMonitor::reset() {
    findings_.clear();
    transactions_.clear();
    for (BusSession& bus_session : sessions_) {
        bus_session.pending.reset();
        bus_session.next_transaction_id = 1;
    }
}

AuditReport auditStream(const std::vector<TimedWord>& words,
                       const SecurityPolicy& policy) {
    BusSecurityMonitor monitor(policy);
    monitor.process(words);
    monitor.finish();
    return monitor.report();
}

} // namespace m1553
