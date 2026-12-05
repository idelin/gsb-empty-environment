#include "dicom_guard/dicom_guard.hpp"

#include "dicom_builder.hpp"
#include "test_framework.hpp"

#include <cstdlib>
#include <fstream>
#include <random>
#include <string>

using namespace dicom_guard;
using dcmtest::Bytes;

namespace {

ScanResult scanBytesSafe(const Bytes& bytes, const Options& options = Options{}) {
    return scan(bytes, options);
}

void expectCode(const char* caseName, const Bytes& sample, FindingCode code,
               const Options& options = Options{}) {
    ScanResult result = scanBytesSafe(sample, options);
    DGUARD_CHECK_MSG(result.blocked, std::string(caseName) + " sample should be blocked:\n" +
                                          result.report());
    DGUARD_CHECK_MSG(result.hasCode(code),
                     std::string(caseName) + " missing expected code " +
                         findingCodeName(code) + "\n" + result.report());
}

}  // namespace

DGUARD_TEST(compliant_explicit_le_is_clean) {
    const Bytes sample = dcmtest::compliantExplicitLeFile();
    ScanResult result = scanBytesSafe(sample);
    DGUARD_CHECK_MSG(result.completed, result.report());
    DGUARD_CHECK_MSG(result.clean(), "expected no findings for compliant Explicit LE image:\n" +
                                        result.report());
    DGUARD_CHECK(result.transferSyntax.recognized);
    DGUARD_CHECK(!result.transferSyntax.bigEndian);
    DGUARD_CHECK(result.transferSyntax.explicitVr);
    DGUARD_CHECK(result.dataElements >= 16);
    DGUARD_CHECK(result.items >= 1);
    DGUARD_CHECK(result.sopClassUid == "1.2.840.10008.5.1.4.1.1.2");
}

DGUARD_TEST(compliant_implicit_le_with_undefined_sq_is_clean) {
    const Bytes sample = dcmtest::compliantImplicitLeFile();
    ScanResult result = scanBytesSafe(sample);
    DGUARD_CHECK_MSG(result.completed, result.report());
    DGUARD_CHECK_MSG(result.clean(), "expected no findings for compliant Implicit LE image:\n" +
                                        result.report());
    DGUARD_CHECK(!result.transferSyntax.explicitVr);
    DGUARD_CHECK(result.transferSyntax.uid == "1.2.840.10008.1.2");
    DGUARD_CHECK(result.maxDepthSeen >= 1);
    DGUARD_CHECK(result.items >= 1);
}

DGUARD_TEST(compliant_big_endian_is_clean) {
    const Bytes sample = dcmtest::compliantBigEndianFile();
    ScanResult result = scanBytesSafe(sample);
    DGUARD_CHECK_MSG(result.completed, result.report());
    DGUARD_CHECK_MSG(result.clean(), "expected no findings for compliant Big Endian image:\n" +
                                        result.report());
    DGUARD_CHECK(result.transferSyntax.bigEndian);
    DGUARD_CHECK(result.transferSyntax.explicitVr);
}

DGUARD_TEST(compliant_encapsulated_bot_valid) {
    const Bytes sample = dcmtest::compliantBotFile();
    ScanResult result = scanBytesSafe(sample);
    DGUARD_CHECK_MSG(result.completed, result.report());
    DGUARD_CHECK_MSG(result.clean(), "expected valid BOT image to be clean:\n" + result.report());
    DGUARD_CHECK(result.transferSyntax.encapsulated);
    DGUARD_CHECK_EQ(result.botOffsets.size(), 2u);
    DGUARD_CHECK_EQ(result.botOffsets[0], 0u);
    DGUARD_CHECK_EQ(result.botOffsets[1], 20u);
}

DGUARD_TEST(compliant_empty_bot_valid) {
    const Bytes sample = dcmtest::compliantEmptyBotFile();
    ScanResult result = scanBytesSafe(sample);
    DGUARD_CHECK_MSG(result.completed, result.report());
    DGUARD_CHECK_MSG(result.clean(), "expected empty BOT image to be clean:\n" + result.report());
    DGUARD_CHECK(result.botOffsets.empty());
}

DGUARD_TEST(shallow_nested_sequence_is_allowed) {
    const Bytes bomb = dcmtest::deepSqBombFile(8, true);
    ScanResult result = scanBytesSafe(bomb);
    DGUARD_CHECK_MSG(result.clean(), "depth-8 nesting should be accepted:\n" + result.report());
    DGUARD_CHECK_EQ(result.maxDepthSeen, 8u);
}

DGUARD_TEST(bad_preamble_magic_detected) {
    expectCode("bad-magic", dcmtest::badMagicFile(), FindingCode::BadPreambleMagic);
}

DGUARD_TEST(file_too_short_detected) {
    ScanResult result = scanBytesSafe(dcmtest::tooShortFile());
    DGUARD_CHECK(result.blocked);
    DGUARD_CHECK(result.hasCode(FindingCode::FileTooShort));

    ScanResult empty = scan(Bytes{});
    DGUARD_CHECK(empty.blocked);
    DGUARD_CHECK(empty.hasCode(FindingCode::FileTooShort));
}

DGUARD_TEST(length_field_beyond_buffer_detected) {
    expectCode("length-oob", dcmtest::lengthOobImplicitFile(),
               FindingCode::LengthExceedsBuffer);
}

DGUARD_TEST(odd_value_length_detected) {
    expectCode("odd-length", dcmtest::oddLengthFile(), FindingCode::OddValueLength);
}

DGUARD_TEST(long_vr_reserved_bits_detected) {
    expectCode("reserved", dcmtest::reservedBitsNonZeroFile(),
               FindingCode::VrReservedBitsNonZero);
}

DGUARD_TEST(tag_order_violation_detected) {
    expectCode("tag-order", dcmtest::tagOrderViolationFile(), FindingCode::TagOrderViolation);
}

DGUARD_TEST(deep_nested_sq_bomb_blocked_by_depth_limit) {
    const Bytes bomb = dcmtest::deepSqBombFile(128, true);
    ScanResult result = scanBytesSafe(bomb);
    DGUARD_CHECK(result.blocked);
    DGUARD_CHECK(result.hasCode(FindingCode::NestingDepthExceeded));
    DGUARD_CHECK(result.maxDepthSeen > Options{}.maxNestingDepth);
}

DGUARD_TEST(deep_nested_sq_bomb_also_covers_implicit) {
    const Bytes bomb = dcmtest::deepSqBombFile(96, false);
    Options options;
    options.maxNestingDepth = 48;
    ScanResult result = scanBytesSafe(bomb, options);
    DGUARD_CHECK(result.blocked);
    DGUARD_CHECK(result.hasCode(FindingCode::NestingDepthExceeded));
}

DGUARD_TEST(depth_limit_configurable_allows_deep_well_formed) {
    const Bytes bomb = dcmtest::deepSqBombFile(128, true);
    Options options;
    options.maxNestingDepth = 256;
    ScanResult result = scanBytesSafe(bomb, options);
    DGUARD_CHECK_MSG(result.clean(),
                     "with raised depth limit the well-formed deep chain should parse:\n" +
                         result.report());
    DGUARD_CHECK_EQ(result.maxDepthSeen, 128u);
}

DGUARD_TEST(undefined_sequence_missing_delimiter_detected) {
    expectCode("sq-no-delim", dcmtest::sequenceMissingDelimiterFile(),
               FindingCode::UndefinedSequenceMissingDelimiter);
}

DGUARD_TEST(undefined_item_missing_delimiter_detected) {
    expectCode("item-no-delim", dcmtest::itemMissingDelimiterFile(),
               FindingCode::UndefinedItemMissingDelimiter);
}

DGUARD_TEST(bot_32bit_wrap_around_detected) {
    ScanResult result = scanBytesSafe(dcmtest::botWrapFile());
    DGUARD_CHECK(result.blocked);
    DGUARD_CHECK(result.hasCode(FindingCode::BotOffsetWrapAround));
    DGUARD_CHECK(result.hasCode(FindingCode::BotOffsetOutOfBounds));
}

DGUARD_TEST(bot_offset_out_of_bounds_detected) {
    expectCode("bot-oob", dcmtest::botOobFile(), FindingCode::BotOffsetOutOfBounds);
}

DGUARD_TEST(bot_offset_overlap_detected) {
    expectCode("bot-overlap", dcmtest::botOverlapFile(), FindingCode::BotOffsetOverlap);
}

DGUARD_TEST(bot_misaligned_length_detected) {
    expectCode("bot-misaligned", dcmtest::botMisalignedFile(),
               FindingCode::BotLengthNotMultipleOf4);
}

DGUARD_TEST(private_tag_inflation_detected) {
    expectCode("private-inflation", dcmtest::privateInflationFile(),
               FindingCode::PrivateTagInflation);
}

DGUARD_TEST(private_undeclared_block_detected) {
    expectCode("private-undeclared", dcmtest::privateUndeclaredFile(),
               FindingCode::PrivateTagUndeclaredBlock);
}

DGUARD_TEST(meta_group_length_mismatch_detected) {
    expectCode("meta-gl", dcmtest::metaGroupLengthMismatchFile(),
               FindingCode::MetaGroupLengthMismatch);
}

DGUARD_TEST(deflated_transfer_syntax_fails_closed) {
    expectCode("deflated", dcmtest::deflatedTsFile(), FindingCode::UnsupportedTransferSyntax);
}

DGUARD_TEST(options_can_disable_checks) {
    Options options;
    options.checkTagOrder = false;
    ScanResult order = scanBytesSafe(dcmtest::tagOrderViolationFile(), options);
    DGUARD_CHECK(!order.hasCode(FindingCode::TagOrderViolation));
    DGUARD_CHECK(order.hasCode(FindingCode::LengthExceedsBuffer) == false);

    Options privateOptions;
    privateOptions.checkPrivateTags = false;
    ScanResult priv = scanBytesSafe(dcmtest::privateInflationFile(), privateOptions);
    DGUARD_CHECK(!priv.hasCode(FindingCode::PrivateTagInflation));
}

DGUARD_TEST(scan_file_roundtrip) {
    const char* tempDirectory = std::getenv("TMPDIR");
    std::string directory = (tempDirectory != nullptr && *tempDirectory != '\0')
                               ? std::string(tempDirectory)
                               : std::string(".");
    const std::string path = directory + "/dicom_guard_unit_sample.dcm";
    const Bytes sample = dcmtest::compliantExplicitLeFile();
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        DGUARD_CHECK(output.good());
        output.write(reinterpret_cast<const char*>(sample.data()),
                     static_cast<std::streamsize>(sample.size()));
    }
    ScanResult result = scanFile(path);
    DGUARD_CHECK_MSG(result.clean(), result.report());
    std::remove(path.c_str());

    ScanResult missing = scanFile(directory + "/definitely_not_a_dicom_guard_file.dcm");
    DGUARD_CHECK(missing.blocked);
    DGUARD_CHECK(missing.hasCode(FindingCode::FileOpenFailed));
}

DGUARD_TEST(all_generated_samples_match_expected_class) {
    struct Expectation {
        const char* fileName;
        FindingCode code;
    };
    const std::vector<Expectation> expectations = {
        {"10_attack_bad_magic.dcm", FindingCode::BadPreambleMagic},
        {"11_attack_too_short.dcm", FindingCode::FileTooShort},
        {"12_attack_length_oob.dcm", FindingCode::LengthExceedsBuffer},
        {"13_attack_odd_length.dcm", FindingCode::OddValueLength},
        {"14_attack_reserved_bits.dcm", FindingCode::VrReservedBitsNonZero},
        {"15_attack_tag_order.dcm", FindingCode::TagOrderViolation},
        {"16_attack_deep_sq_bomb.dcm", FindingCode::NestingDepthExceeded},
        {"17_attack_sq_missing_delimiter.dcm",
         FindingCode::UndefinedSequenceMissingDelimiter},
        {"18_attack_item_missing_delimiter.dcm", FindingCode::UndefinedItemMissingDelimiter},
        {"19_attack_bot_wrap.dcm", FindingCode::BotOffsetWrapAround},
        {"20_attack_bot_oob.dcm", FindingCode::BotOffsetOutOfBounds},
        {"21_attack_bot_overlap.dcm", FindingCode::BotOffsetOverlap},
        {"22_attack_bot_misaligned.dcm", FindingCode::BotLengthNotMultipleOf4},
        {"23_attack_private_inflation.dcm", FindingCode::PrivateTagInflation},
        {"24_attack_private_undeclared.dcm", FindingCode::PrivateTagUndeclaredBlock},
        {"25_attack_meta_group_length_mismatch.dcm",
         FindingCode::MetaGroupLengthMismatch},
        {"26_attack_deflated_ts.dcm", FindingCode::UnsupportedTransferSyntax},
    };

    for (const dcmtest::SampleFile& sample : dcmtest::allSampleFiles()) {
        if (sample.fileName.rfind("0", 0) == 0) {
            ScanResult result = scanBytesSafe(sample.bytes);
            DGUARD_CHECK_MSG(result.clean(),
                              sample.fileName + " should be compliant:\n" + result.report());
            continue;
        }
        for (const Expectation& expectation : expectations) {
            if (sample.fileName == expectation.fileName) {
                ScanResult result = scanBytesSafe(sample.bytes);
                DGUARD_CHECK_MSG(result.hasCode(expectation.code),
                                 sample.fileName + " should raise " +
                                     findingCodeName(expectation.code) + "\n" +
                                     result.report());
                DGUARD_CHECK(result.blocked);
                break;
            }
        }
    }
}

DGUARD_TEST(random_and_truncated_inputs_never_crash) {
    std::mt19937 rng(0xD1C0u);
    std::uniform_int_distribution<int> byteDistribution(0, 255);

    for (int iteration = 0; iteration < 400; ++iteration) {
        const std::size_t size = static_cast<std::size_t>(rng() % 400);
        Bytes random(size);
        for (std::uint8_t& byte : random) {
            byte = static_cast<std::uint8_t>(byteDistribution(rng));
        }
        ScanResult result = scanBytesSafe(random);
        DGUARD_CHECK(result.completed == true || result.blocked);
    }

    const Bytes fixtures[] = {
        dcmtest::compliantExplicitLeFile(),
        dcmtest::compliantImplicitLeFile(),
        dcmtest::compliantBigEndianFile(),
        dcmtest::compliantBotFile(),
        dcmtest::deepSqBombFile(128),
        dcmtest::botWrapFile(),
        dcmtest::privateInflationFile(),
    };

    for (const Bytes& fixture : fixtures) {
        for (std::size_t cut = 0; cut <= fixture.size(); cut += std::max<std::size_t>(1, fixture.size() / 64)) {
            Bytes truncated(fixture.begin(), fixture.begin() + static_cast<std::ptrdiff_t>(cut));
            ScanResult result = scanBytesSafe(truncated);
            DGUARD_CHECK(result.findings.size() <= Options{}.maxFindings + 1);
        }
        for (int cut = 1; cut <= 24; ++cut) {
            const std::size_t size = fixture.size() - static_cast<std::size_t>(cut) %
                                                         std::max<std::size_t>(1, fixture.size());
            Bytes truncated(fixture.begin(), fixture.begin() + static_cast<std::ptrdiff_t>(size));
            ScanResult result = scanBytesSafe(truncated);
            DGUARD_CHECK(result.findings.size() <= Options{}.maxFindings + 1);
        }
    }
}

DGUARD_TEST(api_strings_and_report) {
    DGUARD_CHECK(std::string(findingCodeName(FindingCode::BadPreambleMagic)) ==
                 "BAD_PREAMBLE_MAGIC");
    DGUARD_CHECK(std::string(severityName(Severity::Critical)) == "CRITICAL");
    Finding finding;
    finding.code = FindingCode::LengthExceedsBuffer;
    finding.severity = Severity::Critical;
    finding.group = 0x0010;
    finding.element = 0x0010;
    finding.offset = 1234;
    finding.message = "unit";
    const std::string text = formatFinding(finding);
    DGUARD_CHECK(text.find("LENGTH_EXCEEDS_BUFFER") != std::string::npos);
    DGUARD_CHECK(text.find("(0010,0010)") != std::string::npos);
}

int main() {
    int passed = 0;
    for (const dctest::TestCase& testCase : dctest::testCases()) {
        std::printf("[ RUN  ] %s\n", testCase.name);
        const int failuresBefore = dctest::failureCount();
        testCase.function();
        if (dctest::failureCount() == failuresBefore) {
            std::printf("[  OK  ] %s\n", testCase.name);
            ++passed;
        } else {
            std::printf("[ FAIL ] %s\n", testCase.name);
        }
    }
    std::printf("\n%d/%d test cases passed, %d assertions checked, %d failures\n", passed,
                static_cast<int>(dctest::testCases().size()), dctest::checkCount(),
                dctest::failureCount());
    return dctest::failureCount() == 0 ? 0 : 1;
}
