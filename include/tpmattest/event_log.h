#ifndef TPMATTEST_EVENT_LOG_H
#define TPMATTEST_EVENT_LOG_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "tpmattest/sha256.h"
#include "tpmattest/sha384.h"

namespace tpmattest {

// TPM 2.0 algorithm identifiers (TPM_ALG_ID).
constexpr std::uint16_t kTpmAlgSha1 = 0x0004;
constexpr std::uint16_t kTpmAlgSha256 = 0x000B;
constexpr std::uint16_t kTpmAlgSha384 = 0x000C;

// TCG event types (partial list; see TCG PC Client spec, section "Event Log").
constexpr std::uint32_t kEvPrebootCert = 0x00000000;
constexpr std::uint32_t kEvPostCode = 0x00000001;
constexpr std::uint32_t kEvNoAction = 0x00000003;
constexpr std::uint32_t kEvSeparator = 0x00000004;
constexpr std::uint32_t kEvAction = 0x00000005;
constexpr std::uint32_t kEvEventTag = 0x00000006;
constexpr std::uint32_t kEvSCRTMContents = 0x00000007;
constexpr std::uint32_t kEvSCRTMVersion = 0x00000008;
constexpr std::uint32_t kEvCPURCM = 0x00000009;
constexpr std::uint32_t kEvEfiPlatformConfigFlags = 0x00000010;
constexpr std::uint32_t kEvEfiVariableDriverConfig = 0x80000001;
constexpr std::uint32_t kEvEfiAction = 0x80000002;
constexpr std::uint32_t kEvEfiPlatformFirmwareBlob = 0x80000003;
constexpr std::uint32_t kEvEfiPlatformFirmwareBlob2 = 0x80000004;
constexpr std::uint32_t kEvEfiVariableAuthority = 0x80000007;
constexpr std::uint32_t kEvEfiVariableSPM = 0x80000008;
constexpr std::uint32_t kEvIPL = 0x0000000D;
constexpr std::uint32_t kEvIPLPartitionData = 0x0000000E;
constexpr std::uint32_t kEvNonhostCode = 0x00000011;
constexpr std::uint32_t kEvNonhostConfig = 0x00000012;
constexpr std::uint32_t kEvNonhostInfo = 0x00000013;
constexpr std::uint32_t kEvOmitBootDeviceEvents = 0x00000014;

constexpr std::uint32_t kPcrCount = 24;

// Result of an event log verification attempt.
enum class VerifyError {
    kOk = 0,
    kTruncatedHeader,
    kBadSpecHeaderPcr,
    kBadSpecHeaderType,
    kBadSpecHeaderDigest,
    kEventSizeOverflow,
    kTruncatedSpecEvent,
    kBadSignature,
    kBadPlatformClass,
    kBadSpecMinorVersion,
    kBadUintnSize,
    kUnsupportedAlgorithm,
    kDigestSizeMismatch,
    kDuplicateAlgorithm,
    kEmptyAlgorithmList,
    kTruncatedEvent2,
    kDigestCountMismatch,
    kUnknownDigestAlgorithm,
    kPcrIndexOutOfRange,
    kDanglingTrailingBytes,
    kUnexpectedLegacyEvent,
    kBadStartupLocality,
    kLateStartupLocality,
    kDuplicateStartupLocality,
    kBadSeparatorValue,
    kBadSeparatorLength,
    kDuplicateSeparator,
    kSeparatorDigestMismatch,
    kPlaintextDigestMismatch,
    kLogNotParsed,
    kQuoteBankMissing,
    kQuoteBankUnexpected,
    kQuotePcrSizeMismatch,
    kQuotePcrMismatch,
    kNoEvents,
};

const char* toString(VerifyError error) noexcept;

// Replay policy: which event types require verification of the logged digest
// against the hash of the raw event bytes (TCG "measured directly" events).
struct ReplayPolicy {
    std::set<std::uint32_t> plaintext_check_events{
        kEvIPL,
        kEvIPLPartitionData,
        kEvEfiPlatformFirmwareBlob,
        kEvEfiPlatformFirmwareBlob2,
        kEvEfiVariableDriverConfig,
    };

    // When true, EV_SEPARATOR logged digests must equal Hash(separator value).
    bool strict_separator_digest = true;

    static ReplayPolicy defaultPolicy() { return ReplayPolicy{}; }
};

// One PCR bank carried in a (already signature-verified) TPM2 quote.
struct QuotePcrBank {
    std::uint16_t algorithm = 0;
    // Sparse PCR index -> digest bytes (length must equal the algorithm size).
    std::map<std::uint32_t, std::vector<std::uint8_t>> pcrs;
};

// A parsed TCG_PCR_EVENT2 record.
struct EventRecord {
    std::uint32_t pcr_index = 0;
    std::uint32_t event_type = 0;
    // algorithm id -> digest bytes, in wire order.
    std::map<std::uint16_t, std::vector<std::uint8_t>> digests;
    std::vector<std::uint8_t> event_data;
};

// Offline replayer/verifier for a TCG PC Client Crypto Agile event log.
//
// Typical use:
//   EventLogVerifier verifier;
//   auto err = verifier.parse(log_bytes, ReplayPolicy::defaultPolicy());
//   if (err != VerifyError::kOk) { ... }
//   err = verifier.verifyAgainstQuote(quote_banks);
class EventLogVerifier {
public:
    EventLogVerifier() = default;

    // Parses the full log and replays every active hash bank. On failure the
    // object is left in an unparsed state and replayPcrs() must not be used.
    VerifyError parse(const std::vector<std::uint8_t>& log,
                      const ReplayPolicy& policy = ReplayPolicy::defaultPolicy());

    // Compares replayed PCR banks with the PCR set from a verified quote.
    // Every active bank and every PCR it carries in the quote must match;
    // quote banks for algorithms absent from the log are rejected.
    VerifyError verifyAgainstQuote(const std::vector<QuotePcrBank>& quote_banks) const;

    bool parsed() const noexcept { return parsed_; }
    const std::vector<EventRecord>& events() const noexcept { return events_; }
    const std::vector<std::uint16_t>& activeAlgorithms() const noexcept { return active_algorithms_; }
    VerifyError lastError() const noexcept { return last_error_; }

    // Replayed PCR value; returns an empty vector for an invalid PCR index or
    // an algorithm that is not active in this log.
    std::vector<std::uint8_t> replayPcr(std::uint16_t algorithm,
                                        std::uint32_t pcr_index) const;

    // TPM PCR extend primitive: out = Hash(pcr_value || digest).
    static std::vector<std::uint8_t> extendPcr(std::uint16_t algorithm,
                                               const std::vector<std::uint8_t>& pcr_value,
                                               const std::vector<std::uint8_t>& digest);

private:
    struct BankState {
        std::uint16_t algorithm = 0;
        std::size_t digest_size = 0;
        std::array<std::vector<std::uint8_t>, kPcrCount> pcrs{};
    };

    VerifyError fail(VerifyError error) noexcept;
    VerifyError parseSpecIdEvent(const std::vector<std::uint8_t>& log,
                                 std::size_t& offset);
    VerifyError parseEvent2(const std::vector<std::uint8_t>& log,
                            std::size_t& offset,
                            const ReplayPolicy& policy);
    VerifyError handleNoAction(const EventRecord& record);
    VerifyError handleSeparator(const EventRecord& record,
                                const ReplayPolicy& policy);
    VerifyError replayMeasuredEvent(const EventRecord& record,
                                    const ReplayPolicy& policy);
    void resetState();

    bool parsed_ = false;
    VerifyError last_error_ = VerifyError::kOk;
    std::vector<std::uint16_t> active_algorithms_;
    std::vector<BankState> banks_;
    std::vector<EventRecord> events_;
    bool startup_locality_seen_ = false;
    bool pcr0_extended_ = false;
    std::array<bool, kPcrCount> separator_seen_{};
};

}  // namespace tpmattest

#endif  // TPMATTEST_EVENT_LOG_H
