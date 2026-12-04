// Unit tests for the HDF5 static audit library.
//
// The test binary also supports `--dump-fixtures <dir>` to materialize every
// constructed image as a .h5 file for CLI / external inspection.

#include "hdf5_audit/hdf5_audit.hpp"
#include "hdf5_audit/hdf5_audit_c.h"
#include "hdf5_fixture.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

struct TestEntry {
    const char* name;
    void (*fn)();
};

std::vector<TestEntry>& testRegistry() {
    static std::vector<TestEntry> registry;
    return registry;
}

struct TestRegistrar {
    TestRegistrar(const char* name, void (*fn)()) {
        testRegistry().push_back({name, fn});
    }
};

void checkTrue(bool condition, const char* expression, const char* file,
               int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("  FAIL %s:%d: CHECK(%s)\n", file, line, expression);
    }
}

void checkCode(const hdf5audit::AuditReport& report, hdf5audit::Code code,
               const char* file, int line) {
    ++g_checks;
    if (!report.hasCode(code)) {
        ++g_failures;
        std::printf("  FAIL %s:%d: expected finding code %s\n%s", file, line,
                    hdf5audit::codeName(code), report.toText().c_str());
    }
}

void checkAccepted(const hdf5audit::AuditReport& report, const char* file,
                   int line) {
    ++g_checks;
    if (!report.accepted) {
        ++g_failures;
        std::printf("  FAIL %s:%d: expected accepted report\n%s", file, line,
                    report.toText().c_str());
    }
}

void checkRejected(const hdf5audit::AuditReport& report, const char* file,
                    int line) {
    ++g_checks;
    if (report.accepted) {
        ++g_failures;
        std::printf("  FAIL %s:%d: expected rejected report\n%s", file, line,
                    report.toText().c_str());
    }
}

bool writeFile(const std::string& path, const std::vector<uint8_t>& data) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) return false;
    if (!data.empty()) {
        stream.write(reinterpret_cast<const char*>(data.data()),
                     static_cast<std::streamsize>(data.size()));
    }
    return static_cast<bool>(stream);
}

std::string tempFilePath(const std::string& suffix) {
    std::filesystem::path directory = std::filesystem::temp_directory_path();
    uint64_t stamp = static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    return (directory / ("hdf5_audit_test_" + std::to_string(stamp) + suffix))
        .string();
}

using hdf5audit::AuditReport;
using hdf5audit::Code;
using hdf5audit::Config;

}  // namespace

#define CHECK(condition) checkTrue((condition), #condition, __FILE__, __LINE__)
#define EXPECT_CODE(report, code) checkCode((report), (code), __FILE__, __LINE__)
#define EXPECT_ACCEPTED(report) checkAccepted((report), __FILE__, __LINE__)
#define EXPECT_REJECTED(report) checkRejected((report), __FILE__, __LINE__)

#define TEST_CASE(name)                                                         \
    static void test_##name();                                                  \
    static TestRegistrar registrar_##name(#name, &test_##name);                 \
    static void test_##name()

// ---------------------------------------------------------------------------
// Normal hierarchy
// ---------------------------------------------------------------------------

TEST_CASE(normal_classic_hierarchy) {
    std::vector<uint8_t> image = hf::buildNormalClassic();
    AuditReport report = hdf5audit::auditBytes(image);
    EXPECT_ACCEPTED(report);
    CHECK(report.findings.empty());
    if (!report.findings.empty()) {
        std::printf("%s", report.toText().c_str());
    }
    CHECK(report.superblock.located);
    CHECK(report.superblock.version == 0);
    CHECK(report.superblock.offsetSize == 8);
    CHECK(report.superblock.lengthSize == 8);
    CHECK(report.superblock.magicOffset == 0);
    CHECK(report.superblock.rootOhAddress != 0);
    CHECK(report.stats.datasetsInspected == 1);
    CHECK(report.stats.chunkRecordsInspected == 1);
    CHECK(report.stats.objectHeadersVisited == 3);
    CHECK(report.stats.btreeNodesVisited >= 4);
    CHECK(report.stats.heapNodesVisited >= 2);
    CHECK(report.toJson().find("\"accepted\": true") != std::string::npos);
}

TEST_CASE(normal_hierarchy_is_stable_across_runs) {
    std::vector<uint8_t> image = hf::buildNormalClassic();
    AuditReport first = hdf5audit::auditBytes(image);
    AuditReport second = hdf5audit::auditBytes(image);
    CHECK(first.findings.size() == second.findings.size());
    CHECK(first.stats.messagesParsed == second.stats.messagesParsed);
    CHECK(first.accepted == second.accepted);
}

TEST_CASE(normal_with_userblock_prefix) {
    std::vector<uint8_t> image = hf::buildNormalClassic(512);
    AuditReport report = hdf5audit::auditBytes(image);
    EXPECT_ACCEPTED(report);
    CHECK(report.superblock.magicOffset == 512);
    EXPECT_CODE(report, Code::UserBlockDetected);
}

TEST_CASE(normal_superblock_v2_and_v3) {
    for (uint8_t version : {static_cast<uint8_t>(2), static_cast<uint8_t>(3)}) {
        std::vector<uint8_t> image = hf::buildSuperblockV2File(version);
        AuditReport report = hdf5audit::auditBytes(image);
        EXPECT_ACCEPTED(report);
        CHECK(report.superblock.version == version);
        CHECK(report.superblock.offsetSize == 8);
        CHECK(report.superblock.lengthSize == 8);
    }
}

TEST_CASE(normal_object_header_v2_compact) {
    std::vector<uint8_t> image = hf::buildOhV2CompactNormal();
    AuditReport report = hdf5audit::auditBytes(image);
    EXPECT_ACCEPTED(report);
    CHECK(report.stats.objectHeadersVisited == 1);
    CHECK(report.stats.btreeNodesVisited == 1);
    if (!report.accepted) std::printf("%s", report.toText().c_str());
}

TEST_CASE(config_thresholds_tighten_policy) {
    std::vector<uint8_t> image = hf::buildNormalClassic();

    Config tightChunk;
    tightChunk.maxChunkLogicalBytes = 8;  // normal chunk is 16 bytes
    AuditReport r1 = hdf5audit::auditBytes(image, tightChunk);
    EXPECT_CODE(r1, Code::ChunkLogicalBlockTooLarge);

    Config tightRatio;
    tightRatio.maxCompressionRatio = 0.5;  // normal ratio is ~1.33
    AuditReport r2 = hdf5audit::auditBytes(image, tightRatio);
    EXPECT_CODE(r2, Code::CompressionRatioExceeded);

    Config tightDims;
    tightDims.maxDataspaceElements = 10;  // normal dataspace product is 12
    AuditReport r3 = hdf5audit::auditBytes(image, tightDims);
    EXPECT_CODE(r3, Code::DataspaceProductTooLarge);
}

// ---------------------------------------------------------------------------
// Superblock / magic
// ---------------------------------------------------------------------------

TEST_CASE(magic_not_found) {
    AuditReport report = hdf5audit::auditBytes(hf::buildNoMagic());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::MagicNotFound);
}

TEST_CASE(bad_superblock_version) {
    AuditReport v4 = hdf5audit::auditBytes(hf::buildPatchedNormal(8, 4));
    EXPECT_REJECTED(v4);
    EXPECT_CODE(v4, Code::UnsupportedSuperblockVersion);

    AuditReport v1 = hdf5audit::auditBytes(hf::buildPatchedNormal(8, 1));
    EXPECT_CODE(v1, Code::UnsupportedSuperblockVersion);
}

TEST_CASE(bad_address_and_length_sizes) {
    AuditReport os3 = hdf5audit::auditBytes(hf::buildPatchedNormal(13, 3));
    EXPECT_REJECTED(os3);
    EXPECT_CODE(os3, Code::InvalidOffsetSize);

    AuditReport ls5 = hdf5audit::auditBytes(hf::buildPatchedNormal(14, 5));
    EXPECT_CODE(ls5, Code::InvalidLengthSize);

    AuditReport v2os7 =
        hdf5audit::auditBytes(hf::buildSuperblockV2BadSize());
    EXPECT_CODE(v2os7, Code::InvalidOffsetSize);
}

TEST_CASE(empty_input) {
    AuditReport report = hdf5audit::auditBuffer(nullptr, 0);
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::EmptyInput);
}

TEST_CASE(signature_only_superblock_truncated) {
    std::vector<uint8_t> image(hdf5audit::kHdf5Signature,
                                hdf5audit::kHdf5Signature + 8);
    AuditReport report = hdf5audit::auditBytes(image);
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::SuperblockTruncated);
    CHECK(!report.superblock.located);
}

TEST_CASE(random_bytes_never_crash_or_hang) {
    std::mt19937_64 rng(777);
    for (int iteration = 0; iteration < 2000; ++iteration) {
        std::vector<uint8_t> image(static_cast<size_t>(rng() % 4096));
        for (uint8_t& byte : image) {
            byte = static_cast<uint8_t>(rng() & 0xff);
        }
        Config config;
        config.maxContinuationDepth = 4;
        config.maxBTreeDepth = 4;
        AuditReport report = hdf5audit::auditBytes(image, config);
        (void)report.toJson();
    }
    CHECK(true);
}

// ---------------------------------------------------------------------------
// Object header continuation chains
// ---------------------------------------------------------------------------

TEST_CASE(continuation_offset_out_of_bounds) {
    AuditReport report = hdf5audit::auditBytes(hf::buildContOutOfBounds());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::ContinuationOffsetOutOfBounds);
}

TEST_CASE(continuation_cycle_ab) {
    AuditReport report = hdf5audit::auditBytes(hf::buildContCycleAB());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::ContinuationCycle);
    CHECK(report.stats.continuationBlocksVisited >= 2);
}

TEST_CASE(continuation_self_cycle) {
    AuditReport report = hdf5audit::auditBytes(hf::buildContSelfCycle());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::ContinuationCycle);
}

TEST_CASE(continuation_depth_chain_bounded) {
    AuditReport defaultLimit =
        hdf5audit::auditBytes(hf::buildContDepthChain(40));
    EXPECT_CODE(defaultLimit, Code::ContinuationDepthExceeded);
    CHECK(defaultLimit.stats.continuationBlocksVisited <= 33);

    Config smallDepth;
    smallDepth.maxContinuationDepth = 3;
    AuditReport small =
        hdf5audit::auditBytes(hf::buildContDepthChain(8), smallDepth);
    EXPECT_CODE(small, Code::ContinuationDepthExceeded);
}

// ---------------------------------------------------------------------------
// Local heap
// ---------------------------------------------------------------------------

TEST_CASE(local_heap_bad_magic) {
    AuditReport report = hdf5audit::auditBytes(hf::buildHeapMagicBad());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::LocalHeapMagicInvalid);
}

TEST_CASE(local_heap_free_list_cycle) {
    AuditReport report = hdf5audit::auditBytes(hf::buildHeapFreeCycle());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::LocalHeapFreeListCycle);
}

TEST_CASE(local_heap_free_pointer_out_of_bounds) {
    AuditReport report = hdf5audit::auditBytes(hf::buildHeapFreePointerOob());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::LocalHeapPointerOutOfBounds);
}

// ---------------------------------------------------------------------------
// v1 B-tree
// ---------------------------------------------------------------------------

TEST_CASE(v1_btree_child_pointer_out_of_bounds) {
    AuditReport report = hdf5audit::auditBytes(hf::buildBTreeV1ChildOob());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::BTreePointerOutOfBounds);
}

TEST_CASE(v1_btree_ancestor_cycle) {
    AuditReport report = hdf5audit::auditBytes(hf::buildBTreeV1Cycle());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::BTreeCycle);
}

TEST_CASE(v1_btree_sibling_cycle) {
    AuditReport report = hdf5audit::auditBytes(hf::buildBTreeSiblingCycle());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::BTreeCycle);
}

// ---------------------------------------------------------------------------
// v2 B-tree
// ---------------------------------------------------------------------------

TEST_CASE(v2_btree_cycle) {
    AuditReport report = hdf5audit::auditBytes(hf::buildV2BTreeCycle());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::BTreeCycle);
    CHECK(report.stats.btreeNodesVisited >= 3);
}

TEST_CASE(v2_btree_wild_pointer) {
    AuditReport report = hdf5audit::auditBytes(hf::buildV2BTreeOob());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::BTreePointerOutOfBounds);
}

// ---------------------------------------------------------------------------
// Dataspace arithmetic
// ---------------------------------------------------------------------------

TEST_CASE(dataspace_product_overflow) {
    AuditReport report = hdf5audit::auditBytes(hf::buildDataspaceOverflow());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::DataspaceProductOverflow);
}

TEST_CASE(dataspace_rank_too_large) {
    AuditReport report = hdf5audit::auditBytes(hf::buildDataspaceRankTooLarge());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::DataspaceRankTooLarge);
}

// ---------------------------------------------------------------------------
// Chunk blocks and compression declarations
// ---------------------------------------------------------------------------

TEST_CASE(chunk_logical_block_too_large) {
    AuditReport report = hdf5audit::auditBytes(hf::buildChunkLogicalTooLarge());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::ChunkLogicalBlockTooLarge);
}

TEST_CASE(chunk_dimension_overflow) {
    AuditReport report = hdf5audit::auditBytes(hf::buildChunkDimsOverflow());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::ChunkDimsOverflow);
}

TEST_CASE(compression_ratio_exceeded) {
    AuditReport report =
        hdf5audit::auditBytes(hf::buildCompressionRatioExceeded());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::CompressionRatioExceeded);
}

TEST_CASE(compression_zero_stored_size) {
    AuditReport report =
        hdf5audit::auditBytes(hf::buildCompressionRatioZeroStored());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::CompressionRatioInvalid);
}

// ---------------------------------------------------------------------------
// Filter pipeline and message framing
// ---------------------------------------------------------------------------

TEST_CASE(filter_pipeline_truncated) {
    AuditReport report =
        hdf5audit::auditBytes(hf::buildFilterPipelineTruncated());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::FilterPipelineTruncated);
}

TEST_CASE(filter_count_too_large) {
    AuditReport report =
        hdf5audit::auditBytes(hf::buildFilterCountTooLarge());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::FilterCountTooLarge);
}

TEST_CASE(message_header_truncated) {
    AuditReport report =
        hdf5audit::auditBytes(hf::buildMessageHeaderTruncated());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::MessageHeaderTruncated);
}

TEST_CASE(message_data_truncated) {
    AuditReport report =
        hdf5audit::auditBytes(hf::buildMessageDataTruncated());
    EXPECT_REJECTED(report);
    EXPECT_CODE(report, Code::MessageDataTruncated);
}

// ---------------------------------------------------------------------------
// File API and C ABI
// ---------------------------------------------------------------------------

TEST_CASE(audit_file_roundtrip_and_c_abi) {
    std::string normalPath = tempFilePath(".h5");
    std::string evilPath = tempFilePath(".h5");
    CHECK(writeFile(normalPath, hf::buildNormalClassic()));
    CHECK(writeFile(evilPath, hf::buildContCycleAB()));

    AuditReport normal = hdf5audit::auditFile(normalPath);
    EXPECT_ACCEPTED(normal);
    AuditReport evil = hdf5audit::auditFile(evilPath);
    EXPECT_CODE(evil, Code::ContinuationCycle);

    char* json = hdf5_audit_scan_file(evilPath.c_str());
    CHECK(json != nullptr);
    if (json != nullptr) {
        CHECK(std::string(json).find("ContinuationCycle") != std::string::npos);
        hdf5_audit_free(json);
    }

    AuditReport missing = hdf5audit::auditFile(
        tempFilePath("_does_not_exist.h5"));
    EXPECT_REJECTED(missing);
    EXPECT_CODE(missing, Code::IoError);

    std::error_code error;
    std::filesystem::remove(normalPath, error);
    std::filesystem::remove(evilPath, error);
}

TEST_CASE(report_json_escapes_and_codes) {
    AuditReport report = hdf5audit::auditBytes(hf::buildContCycleAB());
    std::string json = report.toJson();
    CHECK(json.find("\"code\": \"ContinuationCycle\"") != std::string::npos);
    CHECK(json.find("\"severity\": \"critical\"") != std::string::npos);
    CHECK(json.find("\"accepted\": false") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Fixture dumping for CLI / manual inspection
// ---------------------------------------------------------------------------

namespace {

struct FixtureFile {
    const char* name;
    std::vector<uint8_t> (*build)();
};

int dumpFixtures(const std::string& directory) {
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    const FixtureFile fixtures[] = {
        {"normal_classic.h5", [] { return hf::buildNormalClassic(); }},
        {"normal_userblock.h5", [] { return hf::buildNormalClassic(512); }},
        {"sb_v2.h5", [] { return hf::buildSuperblockV2File(2); }},
        {"sb_v3.h5", [] { return hf::buildSuperblockV2File(3); }},
        {"oh_v2_compact.h5", hf::buildOhV2CompactNormal},
        {"no_magic.h5", hf::buildNoMagic},
        {"bad_sb_version.h5", [] { return hf::buildPatchedNormal(8, 4); }},
        {"bad_offset_size.h5", [] { return hf::buildPatchedNormal(13, 3); }},
        {"bad_length_size.h5", [] { return hf::buildPatchedNormal(14, 5); }},
        {"sb_v2_bad_size.h5", hf::buildSuperblockV2BadSize},
        {"cont_oob.h5", hf::buildContOutOfBounds},
        {"cont_cycle_ab.h5", hf::buildContCycleAB},
        {"cont_cycle_self.h5", hf::buildContSelfCycle},
        {"cont_depth.h5", [] { return hf::buildContDepthChain(40); }},
        {"heap_bad_magic.h5", hf::buildHeapMagicBad},
        {"heap_cycle.h5", hf::buildHeapFreeCycle},
        {"heap_oob.h5", hf::buildHeapFreePointerOob},
        {"btree_child_oob.h5", hf::buildBTreeV1ChildOob},
        {"btree_cycle.h5", hf::buildBTreeV1Cycle},
        {"btree_sibling_cycle.h5", hf::buildBTreeSiblingCycle},
        {"v2btree_cycle.h5", hf::buildV2BTreeCycle},
        {"v2btree_oob.h5", hf::buildV2BTreeOob},
        {"ds_overflow.h5", hf::buildDataspaceOverflow},
        {"ds_rank.h5", hf::buildDataspaceRankTooLarge},
        {"chunk_too_large.h5", hf::buildChunkLogicalTooLarge},
        {"chunk_dims_overflow.h5", hf::buildChunkDimsOverflow},
        {"ratio_exceeded.h5", hf::buildCompressionRatioExceeded},
        {"ratio_zero.h5", hf::buildCompressionRatioZeroStored},
        {"filter_truncated.h5", hf::buildFilterPipelineTruncated},
        {"filter_count.h5", hf::buildFilterCountTooLarge},
        {"msg_header_trunc.h5", hf::buildMessageHeaderTruncated},
        {"msg_data_trunc.h5", hf::buildMessageDataTruncated},
    };
    int written = 0;
    for (const FixtureFile& fixture : fixtures) {
        std::vector<uint8_t> image = fixture.build();
        std::string path = (std::filesystem::path(directory) / fixture.name).string();
        if (writeFile(path, image)) {
            ++written;
            std::printf("wrote %s (%zu bytes)\n", fixture.name, image.size());
        } else {
            std::printf("failed to write %s\n", fixture.name);
            return 1;
        }
    }
    std::printf("dumped %d fixtures to %s\n", written, directory.c_str());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 3 && std::string(argv[1]) == "--dump-fixtures") {
        return dumpFixtures(argv[2]);
    }
    std::printf("HDF5 audit unit tests: %zu cases\n", testRegistry().size());
    for (const TestEntry& test : testRegistry()) {
        int before = g_failures;
        std::printf("[ RUN  ] %s\n", test.name);
        test.fn();
        if (g_failures == before) {
            std::printf("[  OK  ] %s\n", test.name);
        } else {
            std::printf("[ FAIL ] %s\n", test.name);
        }
    }
    std::printf("HDF5 audit unit tests: %d checks, %d failures\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
