#include "m1553/m1553_monitor.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_check_count = 0;
int g_failure_count = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        ++g_check_count;                                                                         \
        if (!(condition)) {                                                                      \
            ++g_failure_count;                                                                    \
            std::cerr << "CHECK failed: " << __FILE__ << ':' << __LINE__                         \
                      << " -> " << #condition << '\n';                                            \
        }                                                                                        \
    } while (0)

#define CHECK_EQ(actual, expected)                                                               \
    do {                                                                                         \
        ++g_check_count;                                                                         \
        const auto check_actual = (actual);                                                      \
        const auto check_expected = (expected);                                                  \
        if (!(check_actual == check_expected)) {                                                 \
            ++g_failure_count;                                                                    \
            std::cerr << "CHECK_EQ failed: " << __FILE__ << ':' << __LINE__                      \
                      << " -> " << #actual << " (" << check_actual << ") != " #expected          \
                      << " (" << check_expected << ")\n";                                         \
        }                                                                                        \
    } while (0)

using namespace m1553;

TimedWord makeWord(uint64_t timestamp_ns, uint32_t raw,
                   BusChannel bus = BusChannel::A) {
    return TimedWord{timestamp_ns, bus, raw};
}

TimedWord commandWord(uint64_t timestamp_ns, uint8_t rt_address, bool transmit,
                      uint8_t subaddress, uint8_t count_or_mode,
                      BusChannel bus = BusChannel::A,
                      SyncEncoding encoding = SyncEncoding::WaveformSlots) {
    return makeWord(timestamp_ns,
                    encodeCommandWord(rt_address, transmit, subaddress,
                                      count_or_mode, encoding),
                    bus);
}

TimedWord statusWord(uint64_t timestamp_ns, uint8_t rt_address,
                     uint16_t status_flags = 0,
                     BusChannel bus = BusChannel::A) {
    return makeWord(timestamp_ns, encodeStatusWord(rt_address, status_flags),
                    bus);
}

TimedWord dataWord(uint64_t timestamp_ns, uint16_t payload,
                   BusChannel bus = BusChannel::A) {
    return makeWord(timestamp_ns, encodeDataWord(payload), bus);
}

SecurityPolicy legalPolicy() {
    SecurityPolicy policy;
    policy.allowAllNormalSubaddresses();
    policy.allowModeCode(1);
    policy.allowModeCode(2);
    policy.allowModeCode(3);
    policy.allowModeCode(16);
    policy.allowModeCode(17);
    policy.allowModeCode(18);
    policy.allowModeCode(19);
    policy.allowModeCode(20);
    policy.allowModeCode(21);
    return policy;
}

bool hasFinding(const AuditReport& report, FindingCode code) {
    return std::any_of(report.findings.begin(), report.findings.end(),
                       [code](const Finding& finding) {
                           return finding.code == code;
                       });
}

std::size_t countFindings(const AuditReport& report, FindingCode code) {
    return static_cast<std::size_t>(
        std::count_if(report.findings.begin(), report.findings.end(),
                      [code](const Finding& finding) {
                          return finding.code == code;
                      }));
}

const Finding* findFinding(const AuditReport& report, FindingCode code) {
    const auto it = std::find_if(
        report.findings.begin(), report.findings.end(),
        [code](const Finding& finding) { return finding.code == code; });
    return it == report.findings.end() ? nullptr : &*it;
}

uint16_t allStatusFlags() {
    return static_cast<uint16_t>((1U << 10) | (1U << 9) | (1U << 8) |
                                 (1U << 4) | (1U << 3) | (1U << 2) |
                                 (1U << 1) | (1U << 0));
}

void testWordDecoding() {
    DecodedWord command = decodeWord(
        encodeCommandWord(5, false, 2, 7), 123, BusChannel::A);
    CHECK(command.sync_bits == kSyncCommandStatusWaveform);
    CHECK(command.sync_kind == SyncKind::CommandStatus);
    CHECK(command.rt_address == 5);
    CHECK(!command.transmit);
    CHECK(command.subaddress == 2);
    CHECK(command.count_or_mode == 7);
    CHECK(command.declared_word_count == 7);
    CHECK(!command.mode_command);
    CHECK(command.parity_valid);
    CHECK(command.timestamp_ns == 123);

    DecodedWord zeroCount =
        decodeWord(encodeCommandWord(1, true, 3, 0));
    CHECK(zeroCount.transmit);
    CHECK(zeroCount.declared_word_count == 32);

    DecodedWord mode = decodeWord(encodeCommandWord(9, true, 0x00, 8));
    CHECK(mode.mode_command);
    CHECK(mode.mode_code == 8);
    CHECK(mode.declared_word_count == 0);

    DecodedWord highMode = decodeWord(encodeCommandWord(9, false, 0x1F, 17));
    CHECK(highMode.mode_command);
    CHECK(highMode.subaddress == 0x1F);
    CHECK(highMode.mode_code == 17);

    const uint16_t flags = allStatusFlags();
    DecodedWord status = decodeWord(encodeStatusWord(12, flags));
    CHECK(status.sync_kind == SyncKind::CommandStatus);
    CHECK(status.status_rt_address == 12);
    CHECK(status.status_flags == flags);
    CHECK(status.message_error);
    CHECK(status.instrumentation);
    CHECK(status.service_request);
    CHECK(status.broadcast_command_received);
    CHECK(status.busy);
    CHECK(status.subsystem_flag);
    CHECK(status.dynamic_bus_control_acceptance);
    CHECK(status.terminal_flag);
    CHECK(status.parity_valid);

    DecodedWord data = decodeWord(encodeDataWord(0xA5A5));
    CHECK(data.sync_kind == SyncKind::Data);
    CHECK(data.word_class == WordClass::Data);
    CHECK(data.payload == 0xA5A5);
    CHECK(data.parity_valid);

    const uint32_t badParity = corruptParityBit(encodeDataWord(0x1234));
    DecodedWord tampered = decodeWord(badParity);
    CHECK(!tampered.parity_valid);
    CHECK(tampered.parity == ParityStatus::Invalid);

    const uint32_t badSync = encodeOddParityWord(0b000, 0x1234);
    DecodedWord invalidSync = decodeWord(badSync);
    CHECK(invalidSync.sync_kind == SyncKind::Invalid);

    DecodeOptions fieldOptions;
    fieldOptions.sync_encoding = SyncEncoding::FieldPattern;
    DecodedWord fieldCommand = decodeWord(
        encodeCommandWord(6, true, 4, 5, SyncEncoding::FieldPattern),
        0, BusChannel::A, fieldOptions);
    CHECK(fieldCommand.sync_bits == kSyncCommandStatusField);
    CHECK(fieldCommand.sync_kind == SyncKind::CommandStatus);
    CHECK(fieldCommand.rt_address == 6);
    CHECK(fieldCommand.subaddress == 4);
    CHECK(fieldCommand.count_or_mode == 5);

    DecodedWord explicitCommand = decodeCommandWord(
        encodeCommandWord(4, true, 3, 2));
    CHECK(explicitCommand.word_class == WordClass::Command);
    CHECK(explicitCommand.rt_address == 4);

    DecodedWord explicitStatus = decodeStatusWord(
        encodeStatusWord(13, static_cast<uint16_t>(1U << 1)));
    CHECK(explicitStatus.word_class == WordClass::Status);
    CHECK(explicitStatus.status_rt_address == 13);
    CHECK(explicitStatus.dynamic_bus_control_acceptance);
}

void testLegalFiveTransactionForms() {
    const SecurityPolicy policy = legalPolicy();

    std::vector<TimedWord> bcToRt = {
        commandWord(0, 1, false, 2, 2),
        dataWord(1000, 0x1111),
        dataWord(2000, 0x2222),
        statusWord(6000, 1, 0),
    };
    AuditReport bcToRtReport = auditStream(bcToRt, policy);
    CHECK_EQ(bcToRtReport.findings.size(), 0U);
    CHECK_EQ(bcToRtReport.transactions.size(), 1U);
    CHECK(bcToRtReport.transactions[0].kind ==
          TransactionKind::BcToRtReceive);
    CHECK_EQ(bcToRtReport.transactions[0].primary_rt, 1U);
    CHECK_EQ(bcToRtReport.transactions[0].declared_words, 2U);
    CHECK_EQ(bcToRtReport.transactions[0].observed_data_words, 2U);
    CHECK_EQ(bcToRtReport.transactions[0].observed_status_words, 1U);
    CHECK(bcToRtReport.transactions[0].complete);

    std::vector<TimedWord> rtToBc = {
        commandWord(10000, 2, true, 3, 2),
        statusWord(15000, 2, static_cast<uint16_t>(1U << 8)),
        dataWord(16000, 0x3333),
        dataWord(17000, 0x4444),
    };
    AuditReport rtToBcReport = auditStream(rtToBc, policy);
    CHECK_EQ(rtToBcReport.findings.size(), 0U);
    CHECK_EQ(rtToBcReport.transactions.size(), 1U);
    CHECK(rtToBcReport.transactions[0].kind ==
          TransactionKind::RtToBcTransmit);
    CHECK_EQ(rtToBcReport.transactions[0].observed_data_words, 2U);
    CHECK_EQ(rtToBcReport.transactions[0].observed_status_words, 1U);
    CHECK(rtToBcReport.transactions[0].complete);

    std::vector<TimedWord> rtToRt = {
        commandWord(20000, 3, false, 4, 2),
        commandWord(21000, 5, true, 6, 2),
        statusWord(25000, 5, 0),
        dataWord(25100, 0xA001),
        dataWord(25200, 0xA002),
        statusWord(29200, 3, 0),
    };
    AuditReport rtToRtReport = auditStream(rtToRt, policy);
    CHECK_EQ(rtToRtReport.findings.size(), 0U);
    CHECK_EQ(rtToRtReport.transactions.size(), 1U);
    const TransactionRecord& rtToRtRecord = rtToRtReport.transactions[0];
    CHECK(rtToRtRecord.kind == TransactionKind::RtToRt);
    CHECK_EQ(rtToRtRecord.primary_rt, 3U);
    CHECK_EQ(rtToRtRecord.secondary_rt, 5U);
    CHECK_EQ(rtToRtRecord.declared_words, 2U);
    CHECK_EQ(rtToRtRecord.observed_data_words, 2U);
    CHECK_EQ(rtToRtRecord.observed_status_words, 2U);
    CHECK(rtToRtRecord.complete);

    std::vector<TimedWord> modeNoData = {
        commandWord(30000, 7, true, 0x00, 1),
        statusWord(35000, 7, 0),
    };
    AuditReport modeNoDataReport = auditStream(modeNoData, policy);
    CHECK_EQ(modeNoDataReport.findings.size(), 0U);
    CHECK_EQ(modeNoDataReport.transactions.size(), 1U);
    CHECK(modeNoDataReport.transactions[0].kind ==
          TransactionKind::ModeCommandWithoutData);
    CHECK_EQ(modeNoDataReport.transactions[0].observed_data_words, 0U);
    CHECK_EQ(modeNoDataReport.transactions[0].observed_status_words, 1U);

    std::vector<TimedWord> modeWithDataWrite = {
        commandWord(40000, 8, false, 0x1F, 17),
        dataWord(40100, 0x5678),
        statusWord(45000, 8, 0),
    };
    AuditReport modeWithDataReport = auditStream(modeWithDataWrite, policy);
    CHECK_EQ(modeWithDataReport.findings.size(), 0U);
    CHECK_EQ(modeWithDataReport.transactions.size(), 1U);
    CHECK(modeWithDataReport.transactions[0].kind ==
          TransactionKind::ModeCommandWithData);
    CHECK_EQ(modeWithDataReport.transactions[0].observed_data_words, 1U);
    CHECK_EQ(modeWithDataReport.transactions[0].observed_status_words, 1U);

    std::vector<TimedWord> broadcastData = {
        commandWord(50000, 31, false, 1, 1),
        dataWord(50100, 0xBCBC),
    };
    AuditReport broadcastReport = auditStream(broadcastData, policy);
    CHECK_EQ(broadcastReport.findings.size(), 0U);
    CHECK_EQ(broadcastReport.transactions.size(), 1U);
    CHECK(broadcastReport.transactions[0].kind ==
          TransactionKind::BroadcastBcToRt);
    CHECK(broadcastReport.transactions[0].broadcast);
    CHECK_EQ(broadcastReport.transactions[0].observed_data_words, 1U);
    CHECK_EQ(broadcastReport.transactions[0].observed_status_words, 0U);
    CHECK(broadcastReport.transactions[0].complete);

    std::vector<TimedWord> broadcastMode = {
        commandWord(60000, 31, true, 0x00, 1),
    };
    AuditReport broadcastModeReport = auditStream(broadcastMode, policy);
    CHECK_EQ(broadcastModeReport.findings.size(), 0U);
    CHECK_EQ(broadcastModeReport.transactions.size(), 1U);
    CHECK(broadcastModeReport.transactions[0].kind ==
          TransactionKind::BroadcastModeWithoutData);
    CHECK(broadcastModeReport.transactions[0].broadcast);
    CHECK_EQ(broadcastModeReport.transactions[0].observed_status_words, 0U);
}

void testBusChannelsAreIsolated() {
    const SecurityPolicy policy = legalPolicy();
    std::vector<TimedWord> words = {
        commandWord(0, 1, true, 2, 1, BusChannel::A),
        statusWord(5000, 1, 0, BusChannel::A),
        dataWord(5100, 0x0001, BusChannel::A),
        commandWord(0, 31, false, 1, 1, BusChannel::B),
        dataWord(1000, 0x0002, BusChannel::B),
    };
    AuditReport report = auditStream(words, policy);
    CHECK_EQ(report.findings.size(), 0U);
    CHECK_EQ(report.transactions.size(), 2U);
    CHECK(report.transactions[0].bus == BusChannel::A);
    CHECK(report.transactions[1].bus == BusChannel::B);
}

void testParityTamperDetection() {
    const SecurityPolicy policy = legalPolicy();
    const uint32_t corruptedData =
        corruptParityBit(encodeDataWord(0x1234));
    std::vector<TimedWord> corruptedDataTransaction = {
        commandWord(0, 1, false, 2, 1),
        makeWord(1000, corruptedData),
        statusWord(5000, 1, 0),
    };
    AuditReport report = auditStream(corruptedDataTransaction, policy);
    CHECK(hasFinding(report, FindingCode::ParityTamper));
    CHECK_EQ(countFindings(report, FindingCode::ParityTamper), 1U);
    CHECK_EQ(report.transactions.size(), 1U);
    CHECK_EQ(report.transactions[0].observed_data_words, 1U);

    const uint32_t corruptedCommand =
        corruptParityBit(encodeCommandWord(2, true, 3, 1));
    std::vector<TimedWord> corruptedCommandTransaction = {
        makeWord(0, corruptedCommand),
        statusWord(5000, 2, 0),
        dataWord(5100, 0x7777),
    };
    AuditReport commandReport = auditStream(corruptedCommandTransaction, policy);
    CHECK(hasFinding(commandReport, FindingCode::ParityTamper));
    CHECK_EQ(commandReport.transactions.size(), 1U);
    CHECK(commandReport.transactions[0].kind ==
          TransactionKind::RtToBcTransmit);
}

void testRtToRtCountConflict() {
    const SecurityPolicy policy = legalPolicy();
    std::vector<TimedWord> conflict = {
        commandWord(0, 3, false, 4, 2),
        commandWord(1000, 5, true, 6, 3),
        statusWord(5000, 5, 0),
        dataWord(5100, 0x1111),
        dataWord(5200, 0x2222),
        statusWord(9200, 3, 0),
    };
    AuditReport report = auditStream(conflict, policy);
    CHECK(hasFinding(report, FindingCode::RtToRtCountMismatch));
    const Finding* finding =
        findFinding(report, FindingCode::RtToRtCountMismatch);
    CHECK(finding != nullptr);
    if (finding != nullptr) {
        CHECK_EQ(finding->expected_value, 2U);
        CHECK_EQ(finding->actual_value, 3U);
        CHECK(finding->severity == Severity::Critical);
    }
    CHECK_EQ(report.transactions.size(), 1U);
    CHECK(report.transactions[0].kind == TransactionKind::RtToRt);

    std::vector<TimedWord> sameAddress = {
        commandWord(0, 3, false, 4, 1),
        commandWord(1000, 3, true, 6, 1),
        statusWord(5000, 3, 0),
        dataWord(5100, 0x1111),
        statusWord(9100, 3, 0),
    };
    AuditReport addressReport = auditStream(sameAddress, policy);
    CHECK(hasFinding(addressReport, FindingCode::RtToRtAddressMismatch));

    std::vector<TimedWord> wrongOrder = {
        commandWord(0, 3, false, 4, 1),
        commandWord(100, 5, false, 6, 1),
    };
    AuditReport orderReport = auditStream(wrongOrder, policy);
    CHECK(hasFinding(orderReport, FindingCode::RtToRtCommandOrder));

    std::vector<TimedWord> wrongSourceStatusAddress = {
        commandWord(0, 3, false, 4, 1),
        commandWord(1000, 5, true, 6, 1),
        statusWord(5000, 3, 0),
        dataWord(5100, 0x1111),
        statusWord(9100, 3, 0),
    };
    AuditReport wrongSourceStatusReport =
        auditStream(wrongSourceStatusAddress, policy);
    CHECK(hasFinding(wrongSourceStatusReport,
                     FindingCode::StatusAddressMismatch));
    const Finding* rtRtAddressFinding = findFinding(
        wrongSourceStatusReport, FindingCode::StatusAddressMismatch);
    CHECK(rtRtAddressFinding != nullptr);
    if (rtRtAddressFinding != nullptr) {
        CHECK_EQ(rtRtAddressFinding->expected_value, 5U);
        CHECK_EQ(rtRtAddressFinding->actual_value, 3U);
    }
}

void testBroadcastIllegalStatus() {
    const SecurityPolicy policy = legalPolicy();
    std::vector<TimedWord> illegalResponse = {
        commandWord(0, 31, false, 1, 1),
        dataWord(1000, 0xBEEF),
        statusWord(5000, 31, 0),
    };
    AuditReport report = auditStream(illegalResponse, policy);
    CHECK(hasFinding(report, FindingCode::BroadcastStatusResponse));
    CHECK_EQ(countFindings(report, FindingCode::BroadcastStatusResponse), 1U);
    const Finding* finding =
        findFinding(report, FindingCode::BroadcastStatusResponse);
    CHECK(finding != nullptr);
    if (finding != nullptr) {
        CHECK(finding->bus == BusChannel::A);
        CHECK_EQ(finding->rt_address, 31U);
        CHECK(finding->severity == Severity::Critical);
    }
    CHECK_EQ(report.transactions.size(), 1U);
    CHECK_EQ(report.transactions[0].observed_status_words, 1U);
}

void testResponseTimingWindow() {
    const SecurityPolicy policy = legalPolicy();

    for (uint64_t gap : {4000ULL, 12000ULL}) {
        std::vector<TimedWord> boundary = {
            commandWord(0, 1, true, 2, 1),
            statusWord(gap, 1, 0),
            dataWord(gap + 1000, 0x0001),
        };
        AuditReport report = auditStream(boundary, policy);
        CHECK(!hasFinding(report, FindingCode::ResponseGapTooShort));
        CHECK(!hasFinding(report, FindingCode::ResponseGapTooLong));
        CHECK_EQ(report.findings.size(), 0U);
    }

    std::vector<TimedWord> tooShort = {
        commandWord(0, 1, true, 2, 1),
        statusWord(3999, 1, 0),
        dataWord(4099, 0x0001),
    };
    AuditReport shortReport = auditStream(tooShort, policy);
    CHECK(hasFinding(shortReport, FindingCode::ResponseGapTooShort));
    const Finding* shortFinding =
        findFinding(shortReport, FindingCode::ResponseGapTooShort);
    CHECK(shortFinding != nullptr);
    if (shortFinding != nullptr) {
        CHECK_EQ(shortFinding->gap_ns, 3999ULL);
        CHECK_EQ(shortFinding->expected_value, 4000U);
    }

    std::vector<TimedWord> tooLong = {
        commandWord(0, 1, true, 2, 1),
        statusWord(12001, 1, 0),
        dataWord(12101, 0x0001),
    };
    AuditReport longReport = auditStream(tooLong, policy);
    CHECK(hasFinding(longReport, FindingCode::ResponseGapTooLong));
    const Finding* longFinding =
        findFinding(longReport, FindingCode::ResponseGapTooLong);
    CHECK(longFinding != nullptr);
    if (longFinding != nullptr) {
        CHECK_EQ(longFinding->gap_ns, 12001ULL);
        CHECK_EQ(longFinding->expected_value, 12000U);
    }
}

void testUnauthorizedHighRiskModeAndBusControlTakeover() {
    SecurityPolicy policy;
    policy.allowAllNormalSubaddresses();
    policy.allowModeCode(1);

    const uint16_t dbcAcceptanceFlag = static_cast<uint16_t>(1U << 1);
    std::vector<TimedWord> takeover = {
        commandWord(0, 10, true, 0x00, 0),
        statusWord(5000, 10, dbcAcceptanceFlag),
    };
    AuditReport report = auditStream(takeover, policy);
    CHECK(hasFinding(report, FindingCode::UnauthorizedHighRiskMode));
    CHECK(hasFinding(report, FindingCode::DynamicBusControlAcceptance));
    CHECK(!hasFinding(report, FindingCode::ModeCodeNotAllowed));
    const Finding* modeFinding =
        findFinding(report, FindingCode::UnauthorizedHighRiskMode);
    CHECK(modeFinding != nullptr);
    if (modeFinding != nullptr) {
        CHECK_EQ(modeFinding->mode_code, 0U);
        CHECK_EQ(modeFinding->rt_address, 10U);
        CHECK(modeFinding->severity == Severity::Critical);
    }
    const Finding* dbcFinding =
        findFinding(report, FindingCode::DynamicBusControlAcceptance);
    CHECK(dbcFinding != nullptr);
    if (dbcFinding != nullptr) {
        CHECK_EQ(dbcFinding->rt_address, 10U);
        CHECK(dbcFinding->severity == Severity::Critical);
    }
    CHECK_EQ(report.transactions.size(), 1U);
    CHECK(report.transactions[0].kind ==
          TransactionKind::ModeCommandWithoutData);

    for (uint8_t highRiskCode : {0U, 4U, 6U, 8U}) {
        SecurityPolicy attackPolicy;
        attackPolicy.allowAllNormalSubaddresses();
        attackPolicy.allowModeCode(1);
        std::vector<TimedWord> attack = {
            commandWord(0, 11, true, 0x00, highRiskCode),
            statusWord(5000, 11, 0),
        };
        AuditReport attackReport = auditStream(attack, attackPolicy);
        CHECK(hasFinding(attackReport,
                         FindingCode::UnauthorizedHighRiskMode));
        const Finding* finding = findFinding(
            attackReport, FindingCode::UnauthorizedHighRiskMode);
        CHECK(finding != nullptr);
        if (finding != nullptr) {
            CHECK_EQ(finding->mode_code, highRiskCode);
        }
    }

    SecurityPolicy authorizedPolicy;
    authorizedPolicy.allowAllNormalSubaddresses();
    authorizedPolicy.allowModeCode(0);
    std::vector<TimedWord> authorizedDbc = {
        commandWord(0, 10, true, 0x00, 0),
        statusWord(5000, 10, 0),
    };
    AuditReport authorizedReport =
        auditStream(authorizedDbc, authorizedPolicy);
    CHECK(!hasFinding(authorizedReport,
                      FindingCode::UnauthorizedHighRiskMode));
    CHECK_EQ(authorizedReport.findings.size(), 0U);
}

void testPolicyWhitelistAndCountAddressRules() {
    SecurityPolicy restrictedPolicy;
    restrictedPolicy.allowSubaddress(2);
    restrictedPolicy.allowModeCode(1);

    std::vector<TimedWord> badSubaddress = {
        commandWord(0, 1, false, 9, 1),
        dataWord(1000, 0xABCD),
        statusWord(5000, 1, 0),
    };
    AuditReport subaddressReport =
        auditStream(badSubaddress, restrictedPolicy);
    CHECK(hasFinding(subaddressReport, FindingCode::SubaddressNotAllowed));

    std::vector<TimedWord> disallowedMode = {
        commandWord(0, 1, true, 0x00, 2),
        statusWord(5000, 1, 0),
    };
    AuditReport modeReport = auditStream(disallowedMode, restrictedPolicy);
    CHECK(hasFinding(modeReport, FindingCode::ModeCodeNotAllowed));
    CHECK(!hasFinding(modeReport, FindingCode::UnauthorizedHighRiskMode));

    const SecurityPolicy policy = legalPolicy();
    std::vector<TimedWord> countMismatch = {
        commandWord(0, 1, false, 2, 2),
        dataWord(1000, 0x1111),
        statusWord(5000, 1, 0),
    };
    AuditReport countReport = auditStream(countMismatch, policy);
    CHECK(hasFinding(countReport, FindingCode::DataWordCountMismatch));
    const Finding* countFinding =
        findFinding(countReport, FindingCode::DataWordCountMismatch);
    CHECK(countFinding != nullptr);
    if (countFinding != nullptr) {
        CHECK_EQ(countFinding->expected_value, 2U);
        CHECK_EQ(countFinding->actual_value, 1U);
    }

    std::vector<TimedWord> addressMismatch = {
        commandWord(0, 1, true, 2, 1),
        statusWord(5000, 7, 0),
        dataWord(5100, 0x2222),
    };
    AuditReport addressReport = auditStream(addressMismatch, policy);
    CHECK(hasFinding(addressReport, FindingCode::StatusAddressMismatch));
    const Finding* addressFinding =
        findFinding(addressReport, FindingCode::StatusAddressMismatch);
    CHECK(addressFinding != nullptr);
    if (addressFinding != nullptr) {
        CHECK_EQ(addressFinding->expected_value, 1U);
        CHECK_EQ(addressFinding->actual_value, 7U);
    }

    std::vector<TimedWord> wrongNoDataDirection = {
        makeWord(0, encodeCommandWord(7, false, 0x00, 1)),
        statusWord(5000, 7, 0),
    };
    AuditReport noDataDirectionReport =
        auditStream(wrongNoDataDirection, policy);
    CHECK(hasFinding(noDataDirectionReport,
                     FindingCode::ModeDirectionViolation));
    const Finding* directionFinding = findFinding(
        noDataDirectionReport, FindingCode::ModeDirectionViolation);
    CHECK(directionFinding != nullptr);
    if (directionFinding != nullptr) {
        CHECK_EQ(directionFinding->expected_value, 1U);
        CHECK_EQ(directionFinding->actual_value, 0U);
    }

    std::vector<TimedWord> wrongDataWriteDirection = {
        makeWord(0, encodeCommandWord(8, true, 0x1F, 17)),
        statusWord(5000, 8, 0),
        dataWord(5100, 0x1234),
    };
    AuditReport dataWriteDirectionReport =
        auditStream(wrongDataWriteDirection, policy);
    CHECK(hasFinding(dataWriteDirectionReport,
                     FindingCode::ModeDirectionViolation));
    const Finding* dataDirectionFinding = findFinding(
        dataWriteDirectionReport, FindingCode::ModeDirectionViolation);
    CHECK(dataDirectionFinding != nullptr);
    if (dataDirectionFinding != nullptr) {
        CHECK_EQ(dataDirectionFinding->expected_value, 0U);
        CHECK_EQ(dataDirectionFinding->actual_value, 1U);
    }
}

} // namespace

int main() {
    testWordDecoding();
    testLegalFiveTransactionForms();
    testBusChannelsAreIsolated();
    testParityTamperDetection();
    testRtToRtCountConflict();
    testBroadcastIllegalStatus();
    testResponseTimingWindow();
    testUnauthorizedHighRiskModeAndBusControlTakeover();
    testPolicyWhitelistAndCountAddressRules();

    std::cout << "m1553 security tests: " << g_check_count << " checks, "
              << g_failure_count << " failures\n";
    return g_failure_count == 0 ? 0 : 1;
}
