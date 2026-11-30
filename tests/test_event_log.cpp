#include "test_framework.h"

#include <algorithm>

#include "log_builder.h"
#include "tpmattest/event_log.h"

namespace tpmattest_test {

namespace {

using tpmattest::EventLogVerifier;
using tpmattest::QuotePcrBank;
using tpmattest::ReplayPolicy;
using tpmattest::VerifyError;

const std::vector<std::uint16_t> kBothBanks{
    tpmattest::kTpmAlgSha256, tpmattest::kTpmAlgSha384};

// A realistic dual-bank log: spec ID, StartupLocality(3), SRTM measurement on
// PCR0, separators on PCR0..7, driver config on PCR1, IPL event on PCR4.
Bytes buildValidLog() {
    Bytes log = buildSpecIdEvent();
    appendBytes(log, startupLocalityEvent(0x03U));

    Event2Options srtm;
    srtm.pcr_index = 0;
    srtm.event_type = tpmattest::kEvSCRTMContents;
    srtm.event_data = asBytes("SRTM measurement payload");
    appendBytes(log, buildEvent2(kBothBanks, srtm));

    for (std::uint32_t pcr = 0; pcr <= 7U; ++pcr) {
        appendBytes(log, separatorEvent(pcr, 0xFFFFFFFFU));
    }

    Event2Options driver_config;
    driver_config.pcr_index = 1;
    driver_config.event_type = tpmattest::kEvEfiVariableDriverConfig;
    driver_config.event_data = asBytes("UEFI variable driver config blob");
    appendBytes(log, buildEvent2(kBothBanks, driver_config));

    Event2Options ipl;
    ipl.pcr_index = 4;
    ipl.event_type = tpmattest::kEvIPL;
    ipl.event_data = asBytes("boot loader measurement");
    appendBytes(log, buildEvent2(kBothBanks, ipl));
    return log;
}

// Replays the same sequence independently of the library under test.
std::map<std::uint16_t, std::array<Bytes, tpmattest::kPcrCount>>
independentReplay(const Bytes& log, std::uint8_t startup_locality) {
    std::map<std::uint16_t, std::array<Bytes, tpmattest::kPcrCount>> pcrs;
    for (std::uint16_t algorithm : kBothBanks) {
        for (std::uint32_t pcr = 0; pcr < tpmattest::kPcrCount; ++pcr) {
            pcrs[algorithm][pcr] = Bytes(digestLength(algorithm), 0U);
        }
        pcrs[algorithm][0][0] = startup_locality;
    }

    EventLogVerifier parser;
    CHECK_EQ(parser.parse(log), VerifyError::kOk);
    for (const auto& event : parser.events()) {
        if (event.event_type == tpmattest::kEvNoAction) {
            continue;
        }
        for (std::uint16_t algorithm : kBothBanks) {
            const auto digest_it = event.digests.find(algorithm);
            CHECK_TRUE(digest_it != event.digests.end());
            pcrs[algorithm][event.pcr_index] = independentExtend(
                algorithm, pcrs[algorithm][event.pcr_index], digest_it->second);
        }
    }
    return pcrs;
}

QuotePcrBank quoteBankFrom(
    std::uint16_t algorithm,
    const std::map<std::uint16_t,
                   std::array<Bytes, tpmattest::kPcrCount>>& pcrs,
    std::initializer_list<std::uint32_t> pcr_indexes) {
    QuotePcrBank bank;
    bank.algorithm = algorithm;
    for (std::uint32_t pcr : pcr_indexes) {
        bank.pcrs.emplace(pcr, pcrs.at(algorithm)[pcr]);
    }
    return bank;
}

VerifyError parseBytes(const Bytes& log) {
    EventLogVerifier verifier;
    return verifier.parse(log);
}

}  // namespace

void groupHappyPathReplay() {
    const Bytes log = buildValidLog();
    EventLogVerifier verifier;
    CHECK_EQ(verifier.parse(log), VerifyError::kOk);
    CHECK_TRUE(verifier.parsed());
    CHECK_EQ(verifier.activeAlgorithms().size(), kBothBanks.size());

    // Spec ID is the header, not a replay event: 1 locality + 1 SRTM +
    // 8 separators + driver config + IPL = 12 retained records.
    CHECK_EQ(verifier.events().size(), static_cast<std::size_t>(12));

    const auto expected = independentReplay(log, 0x03U);
    for (std::uint16_t algorithm : kBothBanks) {
        for (std::uint32_t pcr = 0; pcr < tpmattest::kPcrCount; ++pcr) {
            CHECK_TRUE(verifier.replayPcr(algorithm, pcr) ==
                       expected.at(algorithm)[pcr]);
        }
    }

    std::vector<QuotePcrBank> quote;
    quote.push_back(
        quoteBankFrom(tpmattest::kTpmAlgSha256, expected, {0, 1, 4, 7}));
    quote.push_back(
        quoteBankFrom(tpmattest::kTpmAlgSha384, expected, {0, 1, 4, 7}));
    CHECK_EQ(verifier.verifyAgainstQuote(quote), VerifyError::kOk);
}

void groupStartupLocalitySemantics() {
    // Locality 0 leaves PCR0 all-zero before the first extension.
    Bytes log = buildSpecIdEvent();
    appendBytes(log, startupLocalityEvent(0x00U));
    EventLogVerifier verifier;
    CHECK_EQ(verifier.parse(log), VerifyError::kOk);
    const Bytes pcr0 = verifier.replayPcr(tpmattest::kTpmAlgSha256, 0);
    CHECK_TRUE(std::all_of(pcr0.begin(), pcr0.end(),
                           [](std::uint8_t byte) { return byte == 0U; }));

    // Locality 3 seeds the leading byte as 0x03 before any extension.
    Bytes log3 = buildSpecIdEvent();
    appendBytes(log3, startupLocalityEvent(0x03U));
    EventLogVerifier verifier3;
    CHECK_EQ(verifier3.parse(log3), VerifyError::kOk);
    CHECK_EQ(verifier3.replayPcr(tpmattest::kTpmAlgSha256, 0)[0],
              static_cast<std::uint8_t>(0x03U));
    CHECK_EQ(verifier3.replayPcr(tpmattest::kTpmAlgSha384, 0)[0],
              static_cast<std::uint8_t>(0x03U));

    // No StartupLocality at all: PCR0 stays zero-initialized and still parses.
    Bytes no_locality = buildSpecIdEvent();
    Event2Options srtm;
    srtm.pcr_index = 0;
    srtm.event_type = tpmattest::kEvSCRTMContents;
    srtm.event_data = asBytes("first measured event");
    appendBytes(no_locality, buildEvent2(kBothBanks, srtm));
    EventLogVerifier verifier_no_locality;
    CHECK_EQ(verifier_no_locality.parse(no_locality), VerifyError::kOk);

    // Locality after a PCR0 extension is a forged back-dated record.
    Bytes late = buildSpecIdEvent();
    appendBytes(late, buildEvent2(kBothBanks, srtm));
    appendBytes(late, startupLocalityEvent(0x03U));
    CHECK_EQ(parseBytes(late), VerifyError::kLateStartupLocality);

    // Duplicate locality events are rejected even before any extension.
    Bytes duplicate = buildSpecIdEvent();
    appendBytes(duplicate, startupLocalityEvent(0x03U));
    appendBytes(duplicate, startupLocalityEvent(0x00U));
    CHECK_EQ(parseBytes(duplicate), VerifyError::kDuplicateStartupLocality);

    // An unsupported locality value (e.g. 0x01) is rejected.
    Bytes bad_value = buildSpecIdEvent();
    appendBytes(bad_value, startupLocalityEvent(0x01U));
    CHECK_EQ(parseBytes(bad_value), VerifyError::kBadStartupLocality);
}

void groupSeparatorPolicy() {
    const std::uint32_t values[] = {0x00000000U, 0xFFFFFFFFU};
    for (std::uint32_t value : values) {
        Bytes log = buildSpecIdEvent();
        appendBytes(log, separatorEvent(0, value));
        CHECK_EQ(parseBytes(log), VerifyError::kOk);
    }

    // Non-standard separator value.
    Bytes bad_value = buildSpecIdEvent();
    appendBytes(bad_value, separatorEvent(0, 0xDEADBEEFU));
    CHECK_EQ(parseBytes(bad_value), VerifyError::kBadSeparatorValue);

    // Separator event data must be exactly four bytes.
    Bytes bad_length = buildSpecIdEvent();
    Event2Options options;
    options.pcr_index = 0;
    options.event_type = tpmattest::kEvSeparator;
    options.event_data = asBytes("not-four");
    appendBytes(bad_length, buildEvent2(kBothBanks, options));
    CHECK_EQ(parseBytes(bad_length), VerifyError::kBadSeparatorLength);

    // Two separators targeting the same PCR must fail.
    Bytes duplicate = buildSpecIdEvent();
    appendBytes(duplicate, separatorEvent(2, 0xFFFFFFFFU));
    appendBytes(duplicate, separatorEvent(2, 0xFFFFFFFFU));
    CHECK_EQ(parseBytes(duplicate), VerifyError::kDuplicateSeparator);

    // Forged separator whose digest does not hash its 4-byte value.
    Bytes forged = buildSpecIdEvent();
    Event2Options forged_options;
    forged_options.pcr_index = 0;
    forged_options.event_type = tpmattest::kEvSeparator;
    Bytes separator_data;
    appendU32(separator_data, 0xFFFFFFFFU);
    forged_options.event_data = separator_data;
    forged_options.digest_overrides[tpmattest::kTpmAlgSha256] =
        Bytes(tpmattest::Sha256::kDigestSize, 0x7EU);
    forged_options.digest_overrides[tpmattest::kTpmAlgSha384] =
        Bytes(tpmattest::Sha384::kDigestSize, 0x7EU);
    appendBytes(forged, buildEvent2(kBothBanks, forged_options));
    CHECK_EQ(parseBytes(forged), VerifyError::kSeparatorDigestMismatch);
}

void groupPlaintextDigestVerification() {
    Event2Options ipl;
    ipl.pcr_index = 4;
    ipl.event_type = tpmattest::kEvIPL;
    ipl.event_data = asBytes("kernel command line");

    Bytes valid = buildSpecIdEvent();
    appendBytes(valid, buildEvent2(kBothBanks, ipl));
    CHECK_EQ(parseBytes(valid), VerifyError::kOk);

    // Tamper the SHA-384 digest only: the SHA-256 bank would still replay,
    // but the policy must detect the injected multi-bank forgery.
    Event2Options corrupted384 = ipl;
    corrupted384.digest_overrides[tpmattest::kTpmAlgSha384] =
        Bytes(tpmattest::Sha384::kDigestSize, 0x42U);
    Bytes bad384 = buildSpecIdEvent();
    appendBytes(bad384, buildEvent2(kBothBanks, corrupted384));
    CHECK_EQ(parseBytes(bad384), VerifyError::kPlaintextDigestMismatch);

    // Tamper the SHA-256 digest only.
    Event2Options corrupted256 = ipl;
    corrupted256.digest_overrides[tpmattest::kTpmAlgSha256] =
        Bytes(tpmattest::Sha256::kDigestSize, 0x42U);
    Bytes bad256 = buildSpecIdEvent();
    appendBytes(bad256, buildEvent2(kBothBanks, corrupted256));
    CHECK_EQ(parseBytes(bad256), VerifyError::kPlaintextDigestMismatch);

    // An event type outside the policy set is not plaintext-checked, so a
    // mismatched digest still drives replay (quote comparison catches it).
    Event2Options unchecked = ipl;
    unchecked.event_type = tpmattest::kEvAction;
    unchecked.digest_overrides[tpmattest::kTpmAlgSha256] =
        Bytes(tpmattest::Sha256::kDigestSize, 0x11U);
    unchecked.digest_overrides[tpmattest::kTpmAlgSha384] =
        Bytes(tpmattest::Sha384::kDigestSize, 0x11U);
    Bytes unchecked_log = buildSpecIdEvent();
    appendBytes(unchecked_log, buildEvent2(kBothBanks, unchecked));
    CHECK_EQ(parseBytes(unchecked_log), VerifyError::kOk);
}

void groupSpecIdValidation() {
    CHECK_EQ(parseBytes(Bytes{}), VerifyError::kNoEvents);

    SpecIdOptions bad_pcr;
    bad_pcr.pcr_index = 1;
    CHECK_EQ(parseBytes(buildSpecIdEvent(bad_pcr)),
             VerifyError::kBadSpecHeaderPcr);

    SpecIdOptions bad_type;
    bad_type.event_type = tpmattest::kEvAction;
    CHECK_EQ(parseBytes(buildSpecIdEvent(bad_type)),
             VerifyError::kBadSpecHeaderType);

    SpecIdOptions bad_digest;
    bad_digest.zero_legacy_digest = false;
    CHECK_EQ(parseBytes(buildSpecIdEvent(bad_digest)),
             VerifyError::kBadSpecHeaderDigest);

    SpecIdOptions bad_signature;
    bad_signature.signature = "Spec ID Event02";
    CHECK_EQ(parseBytes(buildSpecIdEvent(bad_signature)),
             VerifyError::kBadSignature);

    SpecIdOptions bad_class;
    bad_class.platform_class = 1;
    CHECK_EQ(parseBytes(buildSpecIdEvent(bad_class)),
             VerifyError::kBadPlatformClass);

    SpecIdOptions bad_minor;
    bad_minor.spec_minor = 3;
    CHECK_EQ(parseBytes(buildSpecIdEvent(bad_minor)),
             VerifyError::kBadSpecMinorVersion);

    SpecIdOptions bad_uintn;
    bad_uintn.uintn_size = 4;
    CHECK_EQ(parseBytes(buildSpecIdEvent(bad_uintn)),
             VerifyError::kBadUintnSize);

    SpecIdOptions unknown_alg;
    unknown_alg.algorithms = {tpmattest::kTpmAlgSha256, 0x000DU};
    CHECK_EQ(parseBytes(buildSpecIdEvent(unknown_alg)),
             VerifyError::kUnsupportedAlgorithm);

    SpecIdOptions empty_alg;
    empty_alg.algorithms = {};
    CHECK_EQ(parseBytes(buildSpecIdEvent(empty_alg)),
             VerifyError::kEmptyAlgorithmList);

    SpecIdOptions duplicate_alg;
    duplicate_alg.algorithms = {tpmattest::kTpmAlgSha256,
                                tpmattest::kTpmAlgSha256};
    CHECK_EQ(parseBytes(buildSpecIdEvent(duplicate_alg)),
             VerifyError::kDuplicateAlgorithm);

    // Truncated mid-header.
    Bytes truncated = buildSpecIdEvent();
    truncated.resize(10U);
    CHECK_EQ(parseBytes(truncated), VerifyError::kTruncatedHeader);

    // Truncated inside the spec event body.
    Bytes body_truncated = buildSpecIdEvent();
    body_truncated.resize(body_truncated.size() - 5U);
    CHECK_EQ(parseBytes(body_truncated), VerifyError::kEventSizeOverflow);
}

void groupEvent2StructureAndTamper() {
    const Bytes valid = buildValidLog();

    // PCR index out of range.
    Bytes bad_pcr = buildSpecIdEvent();
    Event2Options options;
    options.pcr_index = 24;
    options.event_data = asBytes("bad pcr");
    appendBytes(bad_pcr, buildEvent2(kBothBanks, options));
    CHECK_EQ(parseBytes(bad_pcr), VerifyError::kPcrIndexOutOfRange);

    // Digest count smaller than the number of active banks.
    Bytes short_digests = buildSpecIdEvent();
    Event2Options one_bank;
    one_bank.event_data = asBytes("only one digest");
    appendBytes(short_digests,
                buildEvent2(std::vector<std::uint16_t>{tpmattest::kTpmAlgSha256},
                            one_bank));
    CHECK_EQ(parseBytes(short_digests), VerifyError::kDigestCountMismatch);

    // Digest for an algorithm the header never declared.
    Bytes unknown_digest = buildSpecIdEvent();
    Event2Options unknown;
    unknown.event_data = asBytes("unknown bank");
    appendBytes(unknown_digest,
                buildEvent2(std::vector<std::uint16_t>{0x000DU, 0x000EU},
                            unknown));
    CHECK_EQ(parseBytes(unknown_digest), VerifyError::kUnknownDigestAlgorithm);

    // PCR 23 is the highest valid index; 24 must be rejected.
    Bytes max_pcr = buildSpecIdEvent();
    Event2Options pcr23;
    pcr23.pcr_index = 23;
    pcr23.event_type = tpmattest::kEvAction;
    pcr23.event_data = asBytes("last valid pcr");
    appendBytes(max_pcr, buildEvent2(kBothBanks, pcr23));
    CHECK_EQ(parseBytes(max_pcr), VerifyError::kOk);

    // A zero digest count cannot cover the active banks.
    Bytes zero_count = buildSpecIdEvent();
    Event2Options zero;
    zero.event_data = asBytes("no digests");
    Bytes zero_event = buildEvent2(kBothBanks, zero);
    zero_event[8] = 0x00U;
    zero_event[9] = 0x00U;
    zero_event[10] = 0x00U;
    zero_event[11] = 0x00U;
    appendBytes(zero_count, zero_event);
    CHECK_EQ(parseBytes(zero_count), VerifyError::kDigestCountMismatch);

    // Corrupt a digest size field so it no longer matches the algorithm.
    Bytes bad_digest_size = buildSpecIdEvent();
    Event2Options sized;
    sized.event_data = asBytes("wrong digest size");
    Bytes sized_event = buildEvent2(kBothBanks, sized);
    sized_event[14] = 0x1FU;  // claim 31 bytes for a SHA-256 digest
    sized_event[15] = 0x00U;
    appendBytes(bad_digest_size, sized_event);
    CHECK_EQ(parseBytes(bad_digest_size), VerifyError::kDigestSizeMismatch);

    // Log truncation: remove the final byte of a complete log.
    Bytes truncated = valid;
    truncated.pop_back();
    CHECK_EQ(parseBytes(truncated), VerifyError::kEventSizeOverflow);

    // Dangling trailing byte after an otherwise complete log.
    Bytes dangling = valid;
    dangling.push_back(0x00U);
    CHECK_EQ(parseBytes(dangling), VerifyError::kDanglingTrailingBytes);

    // A complete log whose final EventSize claims more bytes than remain.
    // Use an event type outside the plaintext policy so the boundary check is
    // the first thing that can fail.
    Bytes oversized = buildSpecIdEvent();
    Event2Options action;
    action.pcr_index = 5;
    action.event_type = tpmattest::kEvAction;
    action.event_data = asBytes("action payload");
    appendBytes(oversized, buildEvent2(kBothBanks, action));
    // EventSize sits immediately before the event data, not at the tail.
    const std::size_t size_field =
        oversized.size() - action.event_data.size() - 4U;
    oversized[size_field] = 0xFFU;
    oversized[size_field + 1] = 0xFFU;
    oversized[size_field + 2] = 0xFFU;
    oversized[size_field + 3] = 0x7FU;
    CHECK_EQ(parseBytes(oversized), VerifyError::kEventSizeOverflow);
}

void groupQuoteComparison() {
    const Bytes log = buildValidLog();
    EventLogVerifier verifier;
    CHECK_EQ(verifier.parse(log), VerifyError::kOk);
    const auto expected = independentReplay(log, 0x03U);

    // Missing an active bank in the quote.
    std::vector<QuotePcrBank> only_sha256;
    only_sha256.push_back(
        quoteBankFrom(tpmattest::kTpmAlgSha256, expected, {0, 1}));
    CHECK_EQ(verifier.verifyAgainstQuote(only_sha256),
             VerifyError::kQuoteBankMissing);

    // Quote carries a bank the log does not know about.
    std::vector<QuotePcrBank> extra_bank;
    extra_bank.push_back(
        quoteBankFrom(tpmattest::kTpmAlgSha256, expected, {0}));
    extra_bank.push_back(
        quoteBankFrom(tpmattest::kTpmAlgSha384, expected, {0}));
    QuotePcrBank phantom;
    phantom.algorithm = 0x000DU;
    phantom.pcrs.emplace(0U, Bytes(32U, 0U));
    extra_bank.push_back(phantom);
    CHECK_EQ(verifier.verifyAgainstQuote(extra_bank),
             VerifyError::kQuoteBankUnexpected);

    // Wrong digest length in the quote.
    std::vector<QuotePcrBank> bad_size;
    bad_size.push_back(
        quoteBankFrom(tpmattest::kTpmAlgSha256, expected, {0}));
    bad_size.push_back(
        quoteBankFrom(tpmattest::kTpmAlgSha384, expected, {0}));
    bad_size[0].pcrs[0U].push_back(0x00U);
    CHECK_EQ(verifier.verifyAgainstQuote(bad_size),
             VerifyError::kQuotePcrSizeMismatch);

    // Tampered PCR value in the SHA-384 bank: SHA-256 matches, the second
    // bank still has to fail (partial-bank spoofing defense).
    std::vector<QuotePcrBank> tampered;
    tampered.push_back(
        quoteBankFrom(tpmattest::kTpmAlgSha256, expected, {0, 1, 4}));
    tampered.push_back(
        quoteBankFrom(tpmattest::kTpmAlgSha384, expected, {0, 1, 4}));
    tampered[1].pcrs[4U][0] =
        static_cast<std::uint8_t>(tampered[1].pcrs[4U][0] ^ 0x01U);
    CHECK_EQ(verifier.verifyAgainstQuote(tampered),
             VerifyError::kQuotePcrMismatch);

    // Quote verification before a successful parse is rejected.
    EventLogVerifier unparsed;
    std::vector<QuotePcrBank> empty_quote;
    CHECK_EQ(unparsed.verifyAgainstQuote(empty_quote),
             VerifyError::kLogNotParsed);

    // A quote PCR index outside [0, 23] cannot be compared against a PCR.
    std::vector<QuotePcrBank> out_of_range;
    out_of_range.push_back(
        quoteBankFrom(tpmattest::kTpmAlgSha256, expected, {0}));
    out_of_range.push_back(
        quoteBankFrom(tpmattest::kTpmAlgSha384, expected, {0}));
    out_of_range[0].pcrs.emplace(24U,
                                 Bytes(tpmattest::Sha256::kDigestSize, 0U));
    CHECK_EQ(verifier.verifyAgainstQuote(out_of_range),
             VerifyError::kPcrIndexOutOfRange);
}

void groupSingleBankAndPolicyOverride() {
    SpecIdOptions options;
    options.algorithms = {tpmattest::kTpmAlgSha256};
    Bytes log = buildSpecIdEvent(options);

    Event2Options measured;
    measured.pcr_index = 0;
    measured.event_type = tpmattest::kEvEfiPlatformFirmwareBlob2;
    measured.event_data = asBytes("firmware volume");
    appendBytes(log, buildEvent2(std::vector<std::uint16_t>{
                        tpmattest::kTpmAlgSha256},
                    measured));
    appendBytes(log, separatorEvent(
                       0, 0x00000000U,
                       std::vector<std::uint16_t>{tpmattest::kTpmAlgSha256}));

    EventLogVerifier verifier;
    CHECK_EQ(verifier.parse(log), VerifyError::kOk);
    CHECK_EQ(verifier.activeAlgorithms().size(),
             static_cast<std::size_t>(1));

    // Relaxing the separator digest check tolerates a non-hash separator
    // digest, while replay still extends with the logged value.
    Bytes relaxed_log = buildSpecIdEvent(options);
    Event2Options forged_separator;
    forged_separator.pcr_index = 0;
    forged_separator.event_type = tpmattest::kEvSeparator;
    Bytes separator_data;
    appendU32(separator_data, 0x00000000U);
    forged_separator.event_data = separator_data;
    forged_separator.digest_overrides[tpmattest::kTpmAlgSha256] =
        Bytes(tpmattest::Sha256::kDigestSize, 0x99U);
    appendBytes(relaxed_log,
                buildEvent2(std::vector<std::uint16_t>{
                                tpmattest::kTpmAlgSha256},
                            forged_separator));

    EventLogVerifier strict;
    CHECK_EQ(strict.parse(relaxed_log),
             VerifyError::kSeparatorDigestMismatch);

    ReplayPolicy relaxed = ReplayPolicy::defaultPolicy();
    relaxed.strict_separator_digest = false;
    EventLogVerifier relaxed_verifier;
    CHECK_EQ(relaxed_verifier.parse(relaxed_log, relaxed), VerifyError::kOk);
}

}  // namespace tpmattest_test
