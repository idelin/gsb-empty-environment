#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace m1553 {

constexpr uint32_t kTwentyBitMask = 0x000FFFFFu;
constexpr uint8_t kSyncCommandStatusWaveform = 0b110;
constexpr uint8_t kSyncDataPattern = 0b001;
constexpr uint8_t kSyncCommandStatusField = 0b100;

constexpr uint64_t kNanosecondsPerMicrosecond = 1000ULL;
constexpr uint64_t kDefaultMinResponseGapNs = 4'000ULL;
constexpr uint64_t kDefaultMaxResponseGapNs = 12'000ULL;

enum class BusChannel : uint8_t { A = 0, B = 1 };

const char* busChannelName(BusChannel bus);

struct TimedWord {
    uint64_t timestamp_ns = 0;
    BusChannel bus = BusChannel::A;
    uint32_t raw = 0;
};

enum class SyncKind : uint8_t {
    Invalid = 0,
    CommandStatus = 1,
    Data = 2,
};

enum class WordClass : uint8_t {
    Invalid = 0,
    Command = 1,
    Status = 2,
    Data = 3,
    CommandStatus = 4,
};

enum class ParityStatus : uint8_t {
    Valid = 0,
    Invalid = 1,
};

enum class SyncEncoding : uint8_t {
    WaveformSlots = 0,
    FieldPattern = 1,
};

struct DecodeOptions {
    SyncEncoding sync_encoding = SyncEncoding::WaveformSlots;
    WordClass forced_class = WordClass::CommandStatus;
};

struct DecodedWord {
    uint32_t raw = 0;
    uint64_t timestamp_ns = 0;
    BusChannel bus = BusChannel::A;
    bool input_is_twenty_bit = true;

    SyncKind sync_kind = SyncKind::Invalid;
    WordClass word_class = WordClass::Invalid;
    ParityStatus parity = ParityStatus::Invalid;
    bool parity_valid = false;

    uint8_t sync_bits = 0;
    uint8_t parity_bit = 0;
    uint16_t payload = 0;

    uint8_t rt_address = 0;
    bool transmit = false;
    uint8_t subaddress = 0;
    uint8_t count_or_mode = 0;
    bool mode_command = false;
    uint8_t mode_code = 0;
    uint8_t declared_word_count = 0;

    uint8_t status_rt_address = 0;
    uint16_t status_flags = 0;
    bool message_error = false;
    bool instrumentation = false;
    bool service_request = false;
    bool broadcast_command_received = false;
    bool busy = false;
    bool subsystem_flag = false;
    bool dynamic_bus_control_acceptance = false;
    bool terminal_flag = false;
};

enum class ModeDirectionRule : uint8_t {
    NoDataTransmitBitOne = 1,
    DataWriteReceiveBitZero = 0,
    DataReadTransmitBitOne = 1,
    DirectionOptional = 2,
    Reserved = 3,
};

struct ModeCodeInfo {
    uint8_t code;
    const char* name;
    bool requires_data_word;
    ModeDirectionRule direction_rule;
    bool high_risk;
};

const ModeCodeInfo* describeModeCode(uint8_t mode_code);
uint8_t normalizedWordCount(uint8_t count_field);
uint32_t encodeOddParityWord(uint8_t sync_bits, uint16_t payload);
uint32_t encodeCommandWord(uint8_t rt_address, bool transmit,
                          uint8_t subaddress, uint8_t count_or_mode,
                          SyncEncoding encoding = SyncEncoding::WaveformSlots);
uint32_t encodeStatusWord(uint8_t rt_address, uint16_t status_flags,
                         SyncEncoding encoding = SyncEncoding::WaveformSlots);
uint32_t encodeDataWord(uint16_t data_payload,
                       SyncEncoding encoding = SyncEncoding::WaveformSlots);
uint32_t corruptParityBit(uint32_t raw_word);
DecodedWord decodeWord(uint32_t raw_word, uint64_t timestamp_ns = 0,
                       BusChannel bus = BusChannel::A,
                       DecodeOptions options = {});
DecodedWord decodeWord(const TimedWord& word, DecodeOptions options = {});
DecodedWord decodeCommandWord(uint32_t raw_word, uint64_t timestamp_ns = 0,
                             BusChannel bus = BusChannel::A,
                             DecodeOptions options = {});
DecodedWord decodeStatusWord(uint32_t raw_word, uint64_t timestamp_ns = 0,
                            BusChannel bus = BusChannel::A,
                            DecodeOptions options = {});

enum class Severity : uint8_t {
    Info = 0,
    Warning = 1,
    Critical = 2,
};

enum class FindingCode : uint16_t {
    None = 0,
    WordOutsideTwentyBits,
    InvalidSyncHeader,
    ParityTamper,
    SubaddressNotAllowed,
    ModeCodeNotAllowed,
    UnauthorizedHighRiskMode,
    ModeDirectionViolation,
    RtToRtCommandOrder,
    RtToRtAddressMismatch,
    RtToRtCountMismatch,
    DataWordCountMismatch,
    StatusAddressMismatch,
    UnsolicitedStatusWord,
    BroadcastStatusResponse,
    ResponseGapTooShort,
    ResponseGapTooLong,
    DynamicBusControlAcceptance,
    UnexpectedWordSequence,
    TransactionIncomplete,
};

const char* findingCodeName(FindingCode code);
const char* severityName(Severity severity);

struct Finding {
    FindingCode code = FindingCode::None;
    Severity severity = Severity::Info;
    BusChannel bus = BusChannel::A;
    uint64_t timestamp_ns = 0;
    uint64_t transaction_id = 0;
    uint8_t rt_address = 0xFF;
    uint8_t mode_code = 0xFF;
    uint32_t expected_value = 0;
    uint32_t actual_value = 0;
    uint64_t gap_ns = 0;
    std::string message;
};

enum class TransactionKind : uint8_t {
    Unknown = 0,
    BcToRtReceive,
    RtToBcTransmit,
    RtToRt,
    ModeCommandWithoutData,
    ModeCommandWithData,
    BroadcastBcToRt,
    BroadcastModeWithoutData,
    BroadcastModeWithData,
};

const char* transactionKindName(TransactionKind kind);

struct TransactionRecord {
    uint64_t id = 0;
    BusChannel bus = BusChannel::A;
    TransactionKind kind = TransactionKind::Unknown;
    uint64_t start_timestamp_ns = 0;
    uint64_t end_timestamp_ns = 0;
    uint8_t primary_rt = 0;
    uint8_t secondary_rt = 0xFF;
    uint8_t subaddress = 0;
    uint8_t declared_words = 0;
    uint8_t observed_data_words = 0;
    uint8_t observed_status_words = 0;
    bool broadcast = false;
    bool complete = false;
    std::vector<FindingCode> finding_codes;
};

struct SecurityPolicy {
    uint64_t min_response_gap_ns = kDefaultMinResponseGapNs;
    uint64_t max_response_gap_ns = kDefaultMaxResponseGapNs;
    SyncEncoding sync_encoding = SyncEncoding::WaveformSlots;

    bool enforce_subaddress_whitelist = true;
    std::set<uint8_t> allowed_subaddresses;
    std::map<uint8_t, std::set<uint8_t>> allowed_rt_subaddresses;

    bool enforce_mode_allowlist = true;
    std::set<uint8_t> allowed_mode_codes;

    std::set<uint8_t> high_risk_mode_codes = {0, 4, 6, 8};
    bool enforce_mode_direction = true;
    bool enforce_response_timing = true;
    bool report_parity_tampering = true;
    bool report_dynamic_bus_control_acceptance = true;

    static SecurityPolicy monitoringDefaults();
    SecurityPolicy& allowSubaddress(uint8_t subaddress);
    SecurityPolicy& allowRtSubaddress(uint8_t rt_address, uint8_t subaddress);
    SecurityPolicy& allowAllNormalSubaddresses();
    SecurityPolicy& allowModeCode(uint8_t mode_code);
    SecurityPolicy& allowModeCodes(const std::vector<uint8_t>& codes);
};

struct AuditReport {
    std::vector<Finding> findings;
    std::vector<TransactionRecord> transactions;
};

class BusSecurityMonitor {
public:
    explicit BusSecurityMonitor(SecurityPolicy policy = SecurityPolicy{});
    ~BusSecurityMonitor();

    std::vector<Finding> process(const TimedWord& word);
    std::vector<Finding> process(const std::vector<TimedWord>& words);
    void finish();

    const std::vector<Finding>& findings() const;
    const std::vector<TransactionRecord>& transactions() const;
    const SecurityPolicy& policy() const;

    AuditReport report() const;
    void reset();

public:
    struct PendingTransaction;

private:
    struct BusSession {
        std::unique_ptr<PendingTransaction> pending;
        uint64_t next_transaction_id = 1;
    };

    SecurityPolicy policy_;
    std::vector<Finding> findings_;
    std::vector<TransactionRecord> transactions_;
    std::array<BusSession, 2> sessions_;

    BusSession& session(BusChannel bus);
    void addFinding(Finding finding);
    void emitWordFindings(const DecodedWord& decoded);
    void startTransaction(const TimedWord& word, const DecodedWord& command);
    void handleCommand(const TimedWord& word, const DecodedWord& command);
    void handleData(const TimedWord& word, const DecodedWord& data);
    void handleStatus(const TimedWord& word, const DecodedWord& status);
    void handleRtRtSecondCommand(const TimedWord& word, const DecodedWord& command);
    void completePending(BusSession& session, uint64_t end_timestamp_ns,
                         bool complete);
    void abandonPending(BusSession& session, uint64_t timestamp_ns,
                        FindingCode reason);
    void auditCompletedTransaction(PendingTransaction& transaction);
    void auditCommandPolicy(const TimedWord& word, const DecodedWord& command,
                            PendingTransaction& transaction);
    void addTimingFinding(PendingTransaction& transaction,
                          const DecodedWord& status, uint64_t gap_ns);
    bool subaddressAllowed(uint8_t subaddress) const;
    bool subaddressAllowedForRt(uint8_t rt_address, uint8_t subaddress) const;
    bool modeAllowed(uint8_t mode_code) const;
};

AuditReport auditStream(const std::vector<TimedWord>& words,
                       const SecurityPolicy& policy = SecurityPolicy{});

} // namespace m1553

