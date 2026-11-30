#include "tpmattest/event_log.h"

#include <algorithm>
#include <cstring>

namespace tpmattest {
namespace {

// Bounded cursor over a little-endian byte stream. Every read is range
// checked; size additions are checked for overflow before use.
class Cursor {
public:
    Cursor(const std::vector<std::uint8_t>& data, std::size_t offset)
        : data_(data), pos_(offset) {}

    bool canRead(std::size_t length) const noexcept {
        if (length > data_.size() || pos_ > (data_.size() - length)) {
            return false;
        }
        return true;
    }

    bool readU8(std::uint8_t& out) noexcept {
        if (!canRead(1)) {
            return false;
        }
        out = data_[pos_];
        pos_ += 1;
        return true;
    }

    bool readU16(std::uint16_t& out) noexcept {
        if (!canRead(2)) {
            return false;
        }
        out = static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(data_[pos_]) |
            (static_cast<std::uint16_t>(data_[pos_ + 1]) << 8));
        pos_ += 2;
        return true;
    }

    bool readU32(std::uint32_t& out) noexcept {
        if (!canRead(4)) {
            return false;
        }
        out = static_cast<std::uint32_t>(data_[pos_]) |
              (static_cast<std::uint32_t>(data_[pos_ + 1]) << 8) |
              (static_cast<std::uint32_t>(data_[pos_ + 2]) << 16) |
              (static_cast<std::uint32_t>(data_[pos_ + 3]) << 24);
        pos_ += 4;
        return true;
    }

    bool readBytes(std::size_t length, std::vector<std::uint8_t>& out) {
        if (!canRead(length)) {
            return false;
        }
        out.assign(data_.begin() + static_cast<std::ptrdiff_t>(pos_),
                   data_.begin() + static_cast<std::ptrdiff_t>(pos_ + length));
        pos_ += length;
        return true;
    }

    bool skip(std::size_t length) noexcept {
        if (!canRead(length)) {
            return false;
        }
        pos_ += length;
        return true;
    }

    std::size_t position() const noexcept { return pos_; }

private:
    const std::vector<std::uint8_t>& data_;
    std::size_t pos_;
};

constexpr std::size_t kLegacyDigestSize = 20;
constexpr std::size_t kSpecSignatureSize = 16;
// Fields preceding VendorInfo: 16 signature + 4 platform class +
// 1 minor + 1 major + 1 errata + 1 UintnSize + 4 algorithm count = 28.
constexpr std::size_t kSpecIdFixedSize = 28;
constexpr std::size_t kMaxAlgCount = 16;

// "Spec ID Event03\0" (16 bytes, including the terminating NUL).
const std::uint8_t kSpecIdSignature[kSpecSignatureSize] = {
    0x53, 0x70, 0x65, 0x63, 0x20, 0x49, 0x44, 0x20,
    0x45, 0x76, 0x65, 0x6e, 0x74, 0x30, 0x33, 0x00};

// "StartupLocality\0" (16 bytes, including the terminating NUL).
const std::uint8_t kStartupLocalitySignature[kSpecSignatureSize] = {
    0x53, 0x74, 0x61, 0x72, 0x74, 0x75, 0x70, 0x4c,
    0x6f, 0x63, 0x61, 0x6c, 0x69, 0x74, 0x79, 0x00};

bool constantTimeEqual(const std::vector<std::uint8_t>& lhs,
                       const std::vector<std::uint8_t>& rhs) noexcept {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < lhs.size(); ++i) {
        diff = static_cast<std::uint8_t>(diff | (lhs[i] ^ rhs[i]));
    }
    return diff == 0U;
}

std::vector<std::uint8_t> toVector(const Sha256::Digest& digest) {
    return std::vector<std::uint8_t>(digest.begin(), digest.end());
}

std::vector<std::uint8_t> toVector(const Sha384::Digest& digest) {
    return std::vector<std::uint8_t>(digest.begin(), digest.end());
}

std::vector<std::uint8_t> hashBytes(std::uint16_t algorithm,
                                    const std::uint8_t* data,
                                    std::size_t length) {
    if (algorithm == kTpmAlgSha256) {
        return toVector(Sha256::hash(data, length));
    }
    if (algorithm == kTpmAlgSha384) {
        return toVector(Sha384::hash(data, length));
    }
    return {};
}

std::vector<std::uint8_t> hashBytes(std::uint16_t algorithm,
                                    const std::vector<std::uint8_t>& data) {
    return hashBytes(algorithm, data.data(), data.size());
}

std::size_t digestSizeFor(std::uint16_t algorithm) noexcept {
    if (algorithm == kTpmAlgSha256) {
        return Sha256::kDigestSize;
    }
    if (algorithm == kTpmAlgSha384) {
        return Sha384::kDigestSize;
    }
    return 0;
}

}  // namespace

const char* toString(VerifyError error) noexcept {
    switch (error) {
        case VerifyError::kOk: return "ok";
        case VerifyError::kTruncatedHeader: return "truncated legacy event header";
        case VerifyError::kBadSpecHeaderPcr: return "spec ID event must target PCR 0";
        case VerifyError::kBadSpecHeaderType: return "spec ID event must be EV_NO_ACTION";
        case VerifyError::kBadSpecHeaderDigest:
            return "spec ID event legacy digest must be 20 zero bytes";
        case VerifyError::kEventSizeOverflow: return "event size addition overflows";
        case VerifyError::kTruncatedSpecEvent: return "truncated TCG_EfiSpecIDEventStruct";
        case VerifyError::kBadSignature: return "bad Spec ID Event03 signature";
        case VerifyError::kBadPlatformClass: return "unsupported platform class";
        case VerifyError::kBadSpecMinorVersion: return "unsupported spec minor version";
        case VerifyError::kBadUintnSize: return "UintnSize must equal 2";
        case VerifyError::kUnsupportedAlgorithm: return "unsupported hash algorithm";
        case VerifyError::kDigestSizeMismatch: return "digest size does not match algorithm";
        case VerifyError::kDuplicateAlgorithm: return "duplicate algorithm in spec ID event";
        case VerifyError::kEmptyAlgorithmList: return "spec ID event lists no algorithms";
        case VerifyError::kTruncatedEvent2: return "truncated TCG_PCR_EVENT2 record";
        case VerifyError::kDigestCountMismatch:
            return "digest count does not match active hash banks";
        case VerifyError::kUnknownDigestAlgorithm:
            return "digest uses an algorithm not declared in spec ID event";
        case VerifyError::kPcrIndexOutOfRange: return "PCR index outside [0, 23]";
        case VerifyError::kDanglingTrailingBytes: return "dangling bytes after final event";
        case VerifyError::kUnexpectedLegacyEvent:
            return "legacy TCG_PCR_EVENT after the spec ID event";
        case VerifyError::kBadStartupLocality: return "malformed StartupLocality event";
        case VerifyError::kLateStartupLocality:
            return "StartupLocality appears after PCR[0] was already extended";
        case VerifyError::kDuplicateStartupLocality:
            return "duplicate StartupLocality event";
        case VerifyError::kBadSeparatorValue:
            return "EV_SEPARATOR value must be 0x00000000 or 0xFFFFFFFF";
        case VerifyError::kBadSeparatorLength: return "EV_SEPARATOR event must be 4 bytes";
        case VerifyError::kDuplicateSeparator: return "duplicate EV_SEPARATOR for a PCR";
        case VerifyError::kSeparatorDigestMismatch:
            return "EV_SEPARATOR digest does not hash its event value";
        case VerifyError::kPlaintextDigestMismatch:
            return "logged digest does not match hash of event data";
        case VerifyError::kLogNotParsed: return "event log has not been successfully parsed";
        case VerifyError::kQuoteBankMissing: return "quote lacks a bank active in the log";
        case VerifyError::kQuoteBankUnexpected:
            return "quote carries a bank absent from the log";
        case VerifyError::kQuotePcrSizeMismatch: return "quote PCR digest has wrong size";
        case VerifyError::kQuotePcrMismatch: return "replayed PCR does not match quote PCR";
        case VerifyError::kNoEvents: return "event log contains no records";
    }
    return "unknown error";
}

VerifyError EventLogVerifier::fail(VerifyError error) noexcept {
    last_error_ = error;
    parsed_ = false;
    return error;
}

void EventLogVerifier::resetState() {
    parsed_ = false;
    last_error_ = VerifyError::kOk;
    active_algorithms_.clear();
    banks_.clear();
    events_.clear();
    startup_locality_seen_ = false;
    pcr0_extended_ = false;
    separator_seen_.fill(false);
}

std::vector<std::uint8_t> EventLogVerifier::extendPcr(
    std::uint16_t algorithm,
    const std::vector<std::uint8_t>& pcr_value,
    const std::vector<std::uint8_t>& digest) {
    std::vector<std::uint8_t> concatenated;
    concatenated.reserve(pcr_value.size() + digest.size());
    concatenated.insert(concatenated.end(), pcr_value.begin(), pcr_value.end());
    concatenated.insert(concatenated.end(), digest.begin(), digest.end());
    return hashBytes(algorithm, concatenated);
}

VerifyError EventLogVerifier::parseSpecIdEvent(const std::vector<std::uint8_t>& log,
                                               std::size_t& offset) {
    Cursor cursor(log, offset);

    std::uint32_t pcr_index = 0;
    std::uint32_t event_type = 0;
    std::vector<std::uint8_t> legacy_digest;
    std::uint32_t event_size = 0;

    if (!cursor.readU32(pcr_index) || !cursor.readU32(event_type) ||
        !cursor.readBytes(kLegacyDigestSize, legacy_digest) ||
        !cursor.readU32(event_size)) {
        return fail(VerifyError::kTruncatedHeader);
    }
    if (pcr_index != 0U) {
        return fail(VerifyError::kBadSpecHeaderPcr);
    }
    if (event_type != kEvNoAction) {
        return fail(VerifyError::kBadSpecHeaderType);
    }
    if (std::any_of(legacy_digest.begin(), legacy_digest.end(),
                    [](std::uint8_t byte) { return byte != 0U; })) {
        return fail(VerifyError::kBadSpecHeaderDigest);
    }
    if (!cursor.canRead(event_size)) {
        return fail(VerifyError::kEventSizeOverflow);
    }

    const std::size_t event_start = cursor.position();
    Cursor body(log, event_start);

    std::vector<std::uint8_t> signature;
    std::uint32_t platform_class = 0;
    std::uint8_t spec_version_minor = 0;
    std::uint8_t spec_version_major = 0;
    std::uint8_t spec_errata = 0;
    std::uint8_t uintn_size = 0;
    std::uint32_t algorithm_count = 0;

    if (!body.readBytes(kSpecSignatureSize, signature) ||
        !body.readU32(platform_class) ||
        !body.readU8(spec_version_minor) ||
        !body.readU8(spec_version_major) ||
        !body.readU8(spec_errata) ||
        !body.readU8(uintn_size) ||
        !body.readU32(algorithm_count)) {
        return fail(VerifyError::kTruncatedSpecEvent);
    }

    if (!std::equal(kSpecIdSignature, kSpecIdSignature + kSpecSignatureSize,
                    signature.begin())) {
        return fail(VerifyError::kBadSignature);
    }
    if (platform_class != 0U) {
        return fail(VerifyError::kBadPlatformClass);
    }
    if (spec_version_minor != 2U) {
        return fail(VerifyError::kBadSpecMinorVersion);
    }
    if (uintn_size != 2U) {
        return fail(VerifyError::kBadUintnSize);
    }
    if (algorithm_count == 0U) {
        return fail(VerifyError::kEmptyAlgorithmList);
    }
    if (algorithm_count > kMaxAlgCount) {
        return fail(VerifyError::kUnsupportedAlgorithm);
    }
    // Minimum event body: 28 fixed bytes plus the whole algorithm table.
    // VendorInfo may legitimately be empty. Reject short declarations early.
    const std::uint64_t min_event_size =
        static_cast<std::uint64_t>(kSpecIdFixedSize) +
        (static_cast<std::uint64_t>(algorithm_count) * 4ULL);
    if (static_cast<std::uint64_t>(event_size) < min_event_size ||
        min_event_size > UINT32_MAX) {
        return fail(VerifyError::kTruncatedSpecEvent);
    }

    for (std::uint32_t i = 0; i < algorithm_count; ++i) {
        std::uint16_t algorithm_id = 0;
        std::uint16_t digest_size = 0;
        if (!body.readU16(algorithm_id) || !body.readU16(digest_size)) {
            return fail(VerifyError::kTruncatedSpecEvent);
        }
        const std::size_t expected = digestSizeFor(algorithm_id);
        if (expected == 0U) {
            return fail(VerifyError::kUnsupportedAlgorithm);
        }
        if (static_cast<std::size_t>(digest_size) != expected) {
            return fail(VerifyError::kDigestSizeMismatch);
        }
        if (std::find(active_algorithms_.begin(), active_algorithms_.end(),
                      algorithm_id) != active_algorithms_.end()) {
            return fail(VerifyError::kDuplicateAlgorithm);
        }
        active_algorithms_.push_back(algorithm_id);

        BankState bank;
        bank.algorithm = algorithm_id;
        bank.digest_size = expected;
        for (auto& pcr : bank.pcrs) {
            pcr.assign(expected, 0U);
        }
        banks_.push_back(bank);
    }

    // The declared event must end exactly at its boundary; VendorInfo fills
    // the remaining bytes. Reads are bounded by the whole buffer, so enforce
    // the event's own limit explicitly to stop it bleeding into the next one.
    const std::size_t consumed = body.position() - event_start;
    // Every fixed byte plus the declared algorithm table must fit exactly in
    // the event, leaving VendorInfo as the only trailing region.
    if (consumed > event_size) {
        return fail(VerifyError::kTruncatedSpecEvent);
    }
    offset = event_start + event_size;
    return VerifyError::kOk;
}

VerifyError EventLogVerifier::handleNoAction(const EventRecord& record) {
    // StartupLocality is the only EV_NO_ACTION with replay semantics.
    if (record.event_data.size() != (kSpecSignatureSize + 1U)) {
        return VerifyError::kOk;
    }
    if (!std::equal(kStartupLocalitySignature,
                    kStartupLocalitySignature + kSpecSignatureSize,
                    record.event_data.begin())) {
        return VerifyError::kOk;
    }

    if (record.pcr_index != 0U) {
        return fail(VerifyError::kBadStartupLocality);
    }
    if (startup_locality_seen_) {
        return fail(VerifyError::kDuplicateStartupLocality);
    }
    // Any measured event on PCR[0] already fixed its initial value; a
    // locality event arriving now can only be a forged back-dated record.
    if (pcr0_extended_) {
        return fail(VerifyError::kLateStartupLocality);
    }

    const std::uint8_t locality = record.event_data[kSpecSignatureSize];
    if (locality != 0x00U && locality != 0x03U) {
        return fail(VerifyError::kBadStartupLocality);
    }
    for (auto& bank : banks_) {
        bank.pcrs[0].assign(bank.digest_size, 0U);
        bank.pcrs[0][0] = locality;
    }
    startup_locality_seen_ = true;
    return VerifyError::kOk;
}

VerifyError EventLogVerifier::handleSeparator(const EventRecord& record,
                                             const ReplayPolicy& policy) {
    if (record.event_data.size() != 4U) {
        return fail(VerifyError::kBadSeparatorLength);
    }
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4U; ++i) {
        value |= static_cast<std::uint32_t>(record.event_data[i])
                 << (static_cast<unsigned>(i) * 8U);
    }
    if (value != 0x00000000U && value != 0xFFFFFFFFU) {
        return fail(VerifyError::kBadSeparatorValue);
    }
    if (separator_seen_[record.pcr_index]) {
        return fail(VerifyError::kDuplicateSeparator);
    }

    if (policy.strict_separator_digest) {
        for (const auto& entry : record.digests) {
            const std::vector<std::uint8_t> expected =
                hashBytes(entry.first, record.event_data);
            if (!constantTimeEqual(expected, entry.second)) {
                return fail(VerifyError::kSeparatorDigestMismatch);
            }
        }
    }

    for (auto& bank : banks_) {
        const auto found = record.digests.find(bank.algorithm);
        if (found == record.digests.end()) {
            return fail(VerifyError::kDigestCountMismatch);
        }
        bank.pcrs[record.pcr_index] =
            extendPcr(bank.algorithm, bank.pcrs[record.pcr_index], found->second);
    }
    separator_seen_[record.pcr_index] = true;
    if (record.pcr_index == 0U) {
        pcr0_extended_ = true;
    }
    return VerifyError::kOk;
}

VerifyError EventLogVerifier::replayMeasuredEvent(const EventRecord& record,
                                                  const ReplayPolicy& policy) {
    if (policy.plaintext_check_events.count(record.event_type) != 0U) {
        for (const auto& entry : record.digests) {
            const std::vector<std::uint8_t> expected =
                hashBytes(entry.first, record.event_data);
            if (!constantTimeEqual(expected, entry.second)) {
                return fail(VerifyError::kPlaintextDigestMismatch);
            }
        }
    }

    for (auto& bank : banks_) {
        const auto found = record.digests.find(bank.algorithm);
        if (found == record.digests.end()) {
            return fail(VerifyError::kDigestCountMismatch);
        }
        bank.pcrs[record.pcr_index] =
            extendPcr(bank.algorithm, bank.pcrs[record.pcr_index], found->second);
    }
    if (record.pcr_index == 0U) {
        pcr0_extended_ = true;
    }
    return VerifyError::kOk;
}

VerifyError EventLogVerifier::parseEvent2(const std::vector<std::uint8_t>& log,
                                         std::size_t& offset,
                                         const ReplayPolicy& policy) {
    Cursor cursor(log, offset);

    EventRecord record;
    std::uint32_t digest_count = 0;
    std::uint32_t event_size = 0;

    if (!cursor.readU32(record.pcr_index) ||
        !cursor.readU32(record.event_type) ||
        !cursor.readU32(digest_count)) {
        return fail(VerifyError::kTruncatedEvent2);
    }
    if (record.pcr_index >= kPcrCount) {
        return fail(VerifyError::kPcrIndexOutOfRange);
    }
    if (digest_count != active_algorithms_.size()) {
        return fail(VerifyError::kDigestCountMismatch);
    }

    for (std::uint32_t i = 0; i < digest_count; ++i) {
        std::uint16_t algorithm_id = 0;
        std::uint16_t digest_size = 0;
        if (!cursor.readU16(algorithm_id) || !cursor.readU16(digest_size)) {
            return fail(VerifyError::kTruncatedEvent2);
        }
        const auto bank_it =
            std::find(active_algorithms_.begin(), active_algorithms_.end(), algorithm_id);
        if (bank_it == active_algorithms_.end()) {
            return fail(VerifyError::kUnknownDigestAlgorithm);
        }
        const std::size_t expected = digestSizeFor(algorithm_id);
        if (static_cast<std::size_t>(digest_size) != expected) {
            return fail(VerifyError::kDigestSizeMismatch);
        }
        if (record.digests.count(algorithm_id) != 0U) {
            return fail(VerifyError::kDuplicateAlgorithm);
        }
        std::vector<std::uint8_t> digest;
        if (!cursor.readBytes(expected, digest)) {
            return fail(VerifyError::kTruncatedEvent2);
        }
        record.digests.emplace(algorithm_id, std::move(digest));
    }

    if (!cursor.readU32(event_size)) {
        return fail(VerifyError::kTruncatedEvent2);
    }
    // A fully readable EventSize field whose declared length runs past the
    // remaining buffer is an overflowing/corrupt length, distinct from a log
    // that was simply cut off before a record header completed.
    if (!cursor.canRead(event_size)) {
        return fail(VerifyError::kEventSizeOverflow);
    }
    if (!cursor.readBytes(event_size, record.event_data)) {
        return fail(VerifyError::kTruncatedEvent2);
    }

    events_.push_back(std::move(record));
    const EventRecord& parsed = events_.back();
    offset = cursor.position();

    VerifyError result = VerifyError::kOk;
    if (parsed.event_type == kEvNoAction) {
        result = handleNoAction(parsed);
    } else if (parsed.event_type == kEvSeparator) {
        result = handleSeparator(parsed, policy);
    } else {
        result = replayMeasuredEvent(parsed, policy);
    }
    if (result != VerifyError::kOk) {
        return result;  // fail() already recorded the specific error
    }
    return VerifyError::kOk;
}

VerifyError EventLogVerifier::parse(const std::vector<std::uint8_t>& log,
                                    const ReplayPolicy& policy) {
    resetState();

    if (log.empty()) {
        return fail(VerifyError::kNoEvents);
    }

    std::size_t offset = 0;
    VerifyError result = parseSpecIdEvent(log, offset);
    if (result != VerifyError::kOk) {
        return result;
    }

    while (offset < log.size()) {
        // A TCG_PCR_EVENT2 starts with PCRIndex/EventType/Count (12 bytes).
        // One to eleven residual bytes cannot start a record at all: this is
        // a dangling/trailing-byte condition rather than a partial record.
        if ((log.size() - offset) < 12U) {
            return fail(VerifyError::kDanglingTrailingBytes);
        }
        result = parseEvent2(log, offset, policy);
        if (result != VerifyError::kOk) {
            return result;
        }
    }
    if (offset != log.size()) {
        return fail(VerifyError::kDanglingTrailingBytes);
    }

    parsed_ = true;
    last_error_ = VerifyError::kOk;
    return VerifyError::kOk;
}

std::vector<std::uint8_t> EventLogVerifier::replayPcr(std::uint16_t algorithm,
                                                      std::uint32_t pcr_index) const {
    if (!parsed_ || pcr_index >= kPcrCount) {
        return {};
    }
    for (const auto& bank : banks_) {
        if (bank.algorithm == algorithm) {
            return bank.pcrs[pcr_index];
        }
    }
    return {};
}

VerifyError EventLogVerifier::verifyAgainstQuote(
    const std::vector<QuotePcrBank>& quote_banks) const {
    if (!parsed_) {
        return VerifyError::kLogNotParsed;
    }

    for (const auto& bank : banks_) {
        const auto quote_it =
            std::find_if(quote_banks.begin(), quote_banks.end(),
                         [&](const QuotePcrBank& candidate) {
                             return candidate.algorithm == bank.algorithm;
                         });
        if (quote_it == quote_banks.end()) {
            return VerifyError::kQuoteBankMissing;
        }
        for (const auto& pcr_entry : quote_it->pcrs) {
            if (pcr_entry.first >= kPcrCount) {
                return VerifyError::kPcrIndexOutOfRange;
            }
            if (pcr_entry.second.size() != bank.digest_size) {
                return VerifyError::kQuotePcrSizeMismatch;
            }
            if (!constantTimeEqual(pcr_entry.second, bank.pcrs[pcr_entry.first])) {
                return VerifyError::kQuotePcrMismatch;
            }
        }
    }

    for (const auto& quote_bank : quote_banks) {
        const bool known =
            std::find(active_algorithms_.begin(), active_algorithms_.end(),
                      quote_bank.algorithm) != active_algorithms_.end();
        if (!known) {
            return VerifyError::kQuoteBankUnexpected;
        }
    }
    return VerifyError::kOk;
}

}  // namespace tpmattest
