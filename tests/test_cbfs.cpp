#include "cbfs_audit/cbfs_audit.hpp"
#include "cbfs_sample_factory.hpp"
#include "test_framework.hpp"

#include <exception>
#include <cstdio>
#include <string>
#include <vector>

using cbfs_audit::AuditOptions;
using cbfs_audit::AuditResult;
using cbfs_audit::FileRecord;
using cbfs_audit::FindingCode;

namespace {

AuditResult audit(const std::vector<std::uint8_t>& image, AuditOptions options = {}) {
    return cbfs_audit::auditBuffer(image, options);
}

const FileRecord* findFile(const AuditResult& result, const std::string& name) {
    for (const FileRecord& file : result.files) {
        if (file.name == name) {
            return &file;
        }
    }
    return nullptr;
}

void expectRejectsWith(const std::vector<std::uint8_t>& image, FindingCode code,
                       AuditOptions options = {}) {
    AuditResult result = audit(image, options);
    CHECK_MSG(!result.accepted, result.report());
    CHECK_MSG(result.hasCode(code),
              std::string("expected finding ") + cbfs_audit::findingCodeName(code) +
                  "\n" + result.report());
}

} // namespace

CBFS_TEST(legal_modern_minimal_zero_false_positives) {
    AuditResult result = audit(cbfs_samples::legalModern());
    CHECK_MSG(result.accepted, result.report());
    CHECK_EQ(result.findings.size(), 0u);
    CHECK(result.header.present);
    CHECK_EQ(static_cast<int>(result.header.flavor),
             static_cast<int>(cbfs_audit::HeaderFlavor::ModernLara));
    CHECK_EQ(static_cast<int>(result.header.discovery),
             static_cast<int>(cbfs_audit::HeaderDiscoveryMethod::MagicScan));
    CHECK_EQ(result.header.align, 64u);
    CHECK_EQ(result.header.rom_size, 4096u);
    CHECK_EQ(result.header.first_file_offset, 64u);
    CHECK_EQ(result.files.size(), 4u);
}

CBFS_TEST(legal_modern_records_and_nested_metadata) {
    AuditResult result = audit(cbfs_samples::legalModern());
    CHECK(result.accepted);

    const FileRecord* hello = findFile(result, "hello.txt");
    CHECK(hello != nullptr);
    if (hello) {
        CHECK(hello->name_terminated);
        CHECK_EQ(hello->type, cbfs_audit::detail::kFileTypeRaw);
        CHECK_EQ(hello->data_length, 19u);
        CHECK(hello->data_abs < hello->data_end_abs);
    }

    const FileRecord* config = findFile(result, "etc/cfg.bin");
    CHECK(config != nullptr);
    if (config) {
        CHECK_EQ(config->attributes.size(), 1u);
        CHECK(config->attributes[0].recognized_compression);
        CHECK(config->attributes[0].compression.has_value());
        if (config->attributes[0].compression) {
            CHECK_EQ(config->attributes[0].compression->algorithm,
                     cbfs_audit::detail::kCompressionLz4);
            CHECK_EQ(config->attributes[0].compression->decompressed_size, 64u);
        }
    }

    const FileRecord* stage = findFile(result, "fallback/romstage");
    CHECK(stage != nullptr);
    if (stage && stage->stage) {
        const cbfs_audit::StageInfo& info = *stage->stage;
        CHECK_EQ(info.compression, 0u);
        CHECK_EQ(info.entry, 0x00100000ULL);
        CHECK_EQ(info.load, 0x00100000ULL);
        CHECK_EQ(info.length, 32u);
        CHECK_EQ(info.memlen, 32u);
    } else {
        CHECK_MSG(false, "stage record missing cbfs_stage metadata");
    }

    const FileRecord* empty = findFile(result, "(empty)");
    CHECK(empty != nullptr);
    if (empty) {
        CHECK_EQ(empty->type, cbfs_audit::detail::kFileTypeNull);
    }
}

CBFS_TEST(legal_relative_tail_pointer_discovery) {
    AuditResult result = audit(cbfs_samples::legalRelativePointer());
    CHECK_MSG(result.accepted, result.report());
    CHECK_EQ(result.findings.size(), 0u);
    CHECK(result.header.present);
    CHECK_EQ(static_cast<int>(result.header.discovery),
             static_cast<int>(cbfs_audit::HeaderDiscoveryMethod::TrailingPointer));
    CHECK_EQ(result.header.image_offset, 0x80ULL);
    CHECK_EQ(result.files.size(), 3u);
    CHECK(findFile(result, "ptr/romstage") != nullptr);
}

CBFS_TEST(legal_legacy_orbc_top_aligned_pointer) {
    AuditResult result = audit(cbfs_samples::legalLegacyPointer());
    CHECK_MSG(result.accepted, result.report());
    CHECK_EQ(result.findings.size(), 0u);
    CHECK_EQ(static_cast<int>(result.header.flavor),
             static_cast<int>(cbfs_audit::HeaderFlavor::LegacyOrbc));
    CHECK_EQ(static_cast<int>(result.header.discovery),
             static_cast<int>(cbfs_audit::HeaderDiscoveryMethod::TrailingPointer));
    CHECK_EQ(result.header.image_offset, 0x100ULL);
    CHECK_EQ(result.header.trailing_pointer_value, 0xFFFFF100u);
    CHECK(findFile(result, "legacy/hello.bin") != nullptr);
}

CBFS_TEST(explicit_region_base_support) {
    std::vector<std::uint8_t> image(128, 0x00);
    const std::vector<std::uint8_t> legal = cbfs_samples::legalModern();
    image.insert(image.end(), legal.begin(), legal.end());

    AuditOptions options;
    options.region_base = 128;
    options.region_size = cbfs_samples::kImageSize;
    AuditResult result = audit(image, options);
    CHECK_MSG(result.accepted, result.report());
    CHECK_EQ(result.findings.size(), 0u);
    CHECK_EQ(result.header.image_offset, 128ULL);
    CHECK_EQ(result.files.size(), 4u);
}

CBFS_TEST(bad_header_magic_rejected) {
    AuditOptions options;
    options.header_offset = 0;
    expectRejectsWith(cbfs_samples::badHeaderMagic(), FindingCode::HeaderMagicMismatch,
                      options);
}

CBFS_TEST(bad_header_version_rejected) {
    AuditOptions options;
    options.header_offset = 0;
    expectRejectsWith(cbfs_samples::badHeaderVersion(),
                      FindingCode::HeaderVersionUnsupported, options);
}

CBFS_TEST(truncated_header_rejected) {
    AuditOptions options;
    options.header_offset = 0;
    expectRejectsWith(cbfs_samples::truncatedHeader(), FindingCode::HeaderTruncated,
                      options);
}

CBFS_TEST(explicit_header_offset_out_of_bounds) {
    AuditOptions options;
    options.header_offset = 0x10000;
    expectRejectsWith(cbfs_samples::legalModern(),
                      FindingCode::HeaderOffsetOutOfBounds, options);
}

CBFS_TEST(trailing_pointer_out_of_bounds) {
    AuditResult result = audit(cbfs_samples::headerPointerOutOfBounds());
    CHECK(!result.accepted);
    CHECK(result.hasCode(FindingCode::HeaderPointerOutOfBounds));
    CHECK(result.header.present); // Scan still recovers the real header.
}

CBFS_TEST(trailing_pointer_self_reference) {
    AuditResult result = audit(cbfs_samples::headerPointerSelfReference());
    CHECK(!result.accepted);
    CHECK(result.hasCode(FindingCode::HeaderPointerSelfReference));
}

CBFS_TEST(file_range_unsigned_wrap_detected) {
    expectRejectsWith(cbfs_samples::fileRangeWrap(), FindingCode::FileRangeWrap);
}

CBFS_TEST(file_range_out_of_bounds_detected) {
    expectRejectsWith(cbfs_samples::fileRangeOutOfBounds(),
                      FindingCode::FileRangeOutOfBounds);
}

CBFS_TEST(walk_zero_step_loop_detected) {
    AuditResult result = audit(cbfs_samples::walkZeroStep());
    CHECK(!result.accepted);
    CHECK(result.hasCode(FindingCode::WalkZeroStep));
}

CBFS_TEST(walk_backward_regression_detected) {
    AuditResult result = audit(cbfs_samples::walkBackward());
    CHECK(!result.accepted);
    CHECK(result.hasCode(FindingCode::WalkBackward));
    CHECK(result.hasCode(FindingCode::FileRangeWrap));
}

CBFS_TEST(filename_unterminated_detected) {
    expectRejectsWith(cbfs_samples::filenameUnterminated(),
                      FindingCode::FilenameUnterminated);
}

CBFS_TEST(filename_path_traversal_detected) {
    AuditResult result = audit(cbfs_samples::filenamePathTraversal());
    CHECK(!result.accepted);
    CHECK(result.hasCode(FindingCode::FilenamePathTraversal));
}

CBFS_TEST(attribute_chain_cycle_detected) {
    expectRejectsWith(cbfs_samples::attributeChainCycle(),
                      FindingCode::AttributeChainCycle);
}

CBFS_TEST(attribute_length_out_of_range_detected) {
    expectRejectsWith(cbfs_samples::attributeLengthOutOfRange(),
                      FindingCode::AttributeLengthOutOfRange);
}

CBFS_TEST(payload_overlap_alias_detected) {
    AuditResult result = audit(cbfs_samples::payloadOverlap());
    CHECK(!result.accepted);
    CHECK(result.countCode(FindingCode::PayloadOverlap) >= 1u);
    CHECK(result.files.size() >= 2u);
}

CBFS_TEST(compression_bomb_detected) {
    AuditResult result = audit(cbfs_samples::compressionBomb());
    CHECK(!result.accepted);
    CHECK_EQ(result.countCode(FindingCode::CompressionBomb), 1u);
}

CBFS_TEST(stage_compression_bomb_detected) {
    expectRejectsWith(cbfs_samples::stageCompressionBomb(),
                      FindingCode::CompressionBomb);
}

CBFS_TEST(expansion_budget_is_configurable) {
    AuditOptions strict;
    strict.max_expansion_ratio = 1; // 4GiB / 16 bytes still exceeds even this? use large below.
    AuditResult strict_result = audit(cbfs_samples::compressionBomb(), strict);
    CHECK(!strict_result.accepted);
    CHECK(strict_result.hasCode(FindingCode::CompressionBomb));

    AuditOptions lenient;
    lenient.max_expansion_ratio = 1'000'000'000ULL; // 268M ratio < 1e9 budget.
    AuditResult lenient_result = audit(cbfs_samples::compressionBomb(), lenient);
    CHECK_MSG(lenient_result.accepted, lenient_result.report());
    CHECK(!lenient_result.hasCode(FindingCode::CompressionBomb));
}

CBFS_TEST(random_image_without_cbfs_rejected) {
    AuditResult result = audit(cbfs_samples::randomImage());
    CHECK(!result.accepted);
    CHECK(result.hasCode(FindingCode::HeaderNotFound));
}

// Every generated sample must behave consistently: the three legal images pass
// with zero findings; all attack/random samples are rejected by default options.
CBFS_TEST(all_generated_samples_classified_correctly) {
    const auto samples = cbfs_samples::buildAllSamples();
    for (const auto& [name, image] : samples) {
        AuditResult result = audit(image);
        const bool legal = name.rfind("legal", 0) == 0;
        if (legal) {
            CHECK_MSG(result.accepted && result.findings.empty(),
                      name + " should be clean:\n" + result.report());
        } else {
            CHECK_MSG(!result.accepted,
                      name + " should be rejected:\n" + result.report());
        }
    }
}

int main() {
    int failures_before = cbtest::failureCount();
    (void)failures_before;
    int passed = 0;
    for (const cbtest::TestCase& test : cbtest::testRegistry()) {
        cbtest::currentTestName() = test.name.c_str();
        const int before = cbtest::failureCount();
        std::printf("== TEST %s\n", test.name.c_str());
        try {
            test.fn();
        } catch (const std::exception& ex) {
            cbtest::checkTrue(false, "test threw exception", __FILE__, __LINE__,
                              std::string("exception: ") + ex.what());
        } catch (...) {
            cbtest::checkTrue(false, "test threw unknown exception", __FILE__, __LINE__,
                              "");
        }
        const int failed_here = cbtest::failureCount() - before;
        if (failed_here == 0) {
            ++passed;
            std::printf("   PASS (%d checks total)\n", cbtest::checkCount());
        } else {
            std::printf("   FAIL (%d assertion failure(s))\n", failed_here);
        }
    }
    std::printf("\n%d/%zu test cases passed; %d total CHECK assertions, %d failures\n",
                passed, cbtest::testRegistry().size(), cbtest::checkCount(),
                cbtest::failureCount());
    return cbtest::failureCount() == 0 ? 0 : 1;
}
