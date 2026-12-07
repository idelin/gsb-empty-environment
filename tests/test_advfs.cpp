// test_advfs.cpp - self-contained unit tests (no external test framework).
//
// Covers every detection rule from the task, with explicit acceptance tests
// for the four mandated interceptions:
//   1. Mcell chain cycle            -> MCELL_CHAIN_CYCLE
//   2. bsMRT record out of bounds   -> BSMRT_RECORD_OVERRUN (+zero/align)
//   3. SBM free/used contradiction  -> SBM_BLOCK_FREE_BUT_REFERENCED
//   4. Disk block alias             -> BLOCK_ALIAS

#include "advfs/advfs.hpp"
#include "advfs_image_builder.hpp"

#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

using namespace advfs;
using namespace advfs::test;

namespace {

int g_checks = 0;
int g_failures = 0;

void checkTrue(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("  CHECK FAILED %s:%d: %s\n", file, line, expression);
    }
}

#define CHECK(cond) checkTrue(static_cast<bool>(cond), #cond, __FILE__, __LINE__)

#define RUN_TEST(name)                                                        \
    do {                                                                      \
        std::printf("[ RUN  ] %s\n", #name);                                  \
        const int failures_before = g_failures;                               \
        try {                                                                 \
            name();                                                           \
        } catch (const std::exception& ex) {                                  \
            ++g_failures;                                                     \
            std::printf("  TEST EXCEPTION: %s\n", ex.what());                \
        }                                                                     \
        std::printf("[ %s ] %s\n",                                            \
                    g_failures == failures_before ? "PASS" : "FAIL", #name);   \
    } while (false)

ScanResult scan(const std::vector<std::uint8_t>& image) {
    return scanBytes(image);
}

// ---------------------------------------------------------------------------

void test_good_image_is_clean() {
    ScanResult result = scan(buildGoodImage());
    CHECK(result.ok);
    CHECK(result.findings.empty());
    CHECK(result.stats.bmt_pages == 1);
    CHECK(result.stats.sbm_pages == 1);
    CHECK(result.stats.mcells_decoded == 56); // RBMT 28 + BMT 28
    CHECK(result.stats.records_decoded == 2); // BSR_ATTR + BSR_XTNTS
    CHECK(result.stats.bit_files == 1);
    CHECK(result.bit_files.size() == 1);
    CHECK(result.bit_files[0].bf_id == 1001);
    CHECK(result.bit_files[0].active);
    CHECK(result.bit_files[0].extents.size() == 1);
    CHECK(result.bit_files[0].extents[0].vd_blk == 100);
    CHECK(result.bit_files[0].extents[0].block_len == 8);
    CHECK(result.sbm_pages.size() == 1);
    CHECK(result.sbm_pages[0].xor_ok);
    const std::string json = result.toJson(2);
    CHECK(json.find("\"findings\": []") != std::string::npos ||
          json.find("\"findings\": [\n  ]") != std::string::npos);
}

void test_all_four_record_types() {
    ScanResult result = scan(buildAllRecordTypesImage());
    CHECK(result.ok);
    CHECK(result.findings.empty());
    CHECK(result.stats.records_decoded == 4); // ATTR + XTNTS + XTRA + SHADOW
    CHECK(result.bit_files.size() == 1);
    const auto& extents = result.bit_files[0].extents;
    CHECK(extents.size() == 3);
    CHECK(extents[0].record_type == layout::kBsTypeXtnts);
    CHECK(extents[1].record_type == layout::kBsTypeXtraXtnts);
    CHECK(extents[2].record_type == layout::kBsTypeShadowXtnts);
    CHECK(result.toJson().find("BSR_SHADOW_XTNTS") != std::string::npos);
}

// Mandated scenario 1: Mcell chain forms a closed ring.
void test_mcell_chain_cycle() {
    ScanResult result = scan(buildCycleImage());
    CHECK(result.ok);
    CHECK(result.has(FindingCode::McellChainCycle));
    CHECK(result.count(FindingCode::McellChainCycle) == 1);
    CHECK(!result.has(FindingCode::McidSelfReference));
    CHECK(!result.has(FindingCode::McidOutOfRange));

    const Finding* cycle = result.find(FindingCode::McellChainCycle);
    CHECK(cycle != nullptr);
    CHECK(cycle->location.table == TableKind::Bmt);
    CHECK(cycle->location.page == 0);
    const std::string cycle_mcids = cycle->detailText("cycle_mcids");
    CHECK(cycle_mcids.find("0x00000000") != std::string::npos); // p0s0
    CHECK(cycle_mcids.find("0x00000001") != std::string::npos); // p0s1
    CHECK(cycle->detailNumber("cycle_length") == 2);
    CHECK(cycle->severity == Severity::Critical);
}

void test_mcell_self_reference() {
    ScanResult result = scan(buildSelfReferenceImage());
    CHECK(result.has(FindingCode::McidSelfReference));
    CHECK(!result.has(FindingCode::McellChainCycle));
    const Finding* self = result.find(FindingCode::McidSelfReference);
    CHECK(self != nullptr);
    CHECK(self->location.slot == 0);
}

void test_mcid_out_of_range() {
    ScanResult result = scan(buildMcidRangeImage());
    CHECK(result.has(FindingCode::McidOutOfRange));
    CHECK(result.count(FindingCode::McidOutOfRange) == 2);

    const Finding* first = result.find(FindingCode::McidOutOfRange);
    CHECK(first != nullptr);
    CHECK(first->detailNumber("target_page") == 1);
    CHECK(first->detailNumber("table_pages") == 1);

    bool saw_slot_limit = false;
    for (const Finding& finding : result.findings) {
        if (finding.code == FindingCode::McidOutOfRange &&
            finding.detailNumber("target_slot") == layout::kMcellsPerPage) {
            saw_slot_limit = true;
        }
    }
    CHECK(saw_slot_limit);
}

// Mandated scenario 2: bsMRT bCnt zero / misaligned / beyond Mcell payload.
void test_bsmrt_length_faults() {
    ScanResult result = scan(buildBsmrtFaultImage());
    CHECK(result.ok);

    CHECK(result.has(FindingCode::BsmrtLenZero));
    CHECK(result.has(FindingCode::BsmrtLenUnaligned));
    CHECK(result.has(FindingCode::BsmrtRecordOverrun));
    CHECK(result.count(FindingCode::BsmrtRecordOverrun) == 2);

    const Finding* zero = result.find(FindingCode::BsmrtLenZero);
    CHECK(zero != nullptr);
    CHECK(zero->location.slot == 0);
    CHECK(zero->location.record_index == 0);

    const Finding* unaligned = result.find(FindingCode::BsmrtLenUnaligned);
    CHECK(unaligned != nullptr);
    CHECK(unaligned->location.slot == 1);
    CHECK(unaligned->detailNumber("b_cnt") == 7);

    bool saw_mid_overrun = false;
    for (const Finding& finding : result.findings) {
        if (finding.code != FindingCode::BsmrtRecordOverrun) continue;
        if (finding.location.slot == 2 &&
            finding.detailNumber("offset") == 32 &&
            finding.detailNumber("record_end") == 272 &&
            finding.detailNumber("payload_cap") == 256) {
            saw_mid_overrun = true;
        }
        CHECK(finding.detailNumber("record_end") > finding.detailNumber("payload_cap"));
    }
    CHECK(saw_mid_overrun);
}

// Mandated scenario 3 (integrity half): SBM XOR check failure.
void test_sbm_xor_failure() {
    ScanResult result = scan(buildSbmXorImage());
    CHECK(result.has(FindingCode::SbmXorMismatch));
    CHECK(result.count(FindingCode::SbmXorMismatch) == 1);
    CHECK(!result.has(FindingCode::SbmBlockFreeButReferenced));
    const Finding* xor_finding = result.find(FindingCode::SbmXorMismatch);
    CHECK(xor_finding != nullptr);
    CHECK(xor_finding->detailText("stored_xor") != xor_finding->detailText("computed_xor"));

    ScanResult checkword = scan(buildSbmCheckWordImage());
    CHECK(checkword.has(FindingCode::SbmXorMismatch));
    CHECK(checkword.sbm_pages[0].xor_ok == false);
}

// Mandated scenario 3 (contradiction half): active file block marked free.
void test_sbm_block_contradiction() {
    ScanResult result = scan(buildSbmContradictionImage());
    CHECK(result.has(FindingCode::SbmBlockFreeButReferenced));
    CHECK(!result.has(FindingCode::BlockAlias));
    CHECK(!result.has(FindingCode::SbmXorMismatch));

    const Finding* contradiction =
        result.find(FindingCode::SbmBlockFreeButReferenced);
    CHECK(contradiction != nullptr);
    CHECK(contradiction->severity == Severity::Critical);
    CHECK(contradiction->detailNumber("bf_id") == 2001);
    CHECK(contradiction->detailNumber("range_start") == 500);
    CHECK(contradiction->detailNumber("range_end") == 504);
    CHECK(contradiction->detailNumber("free_block") == 500);
    CHECK(contradiction->detailNumber("free_blocks") == 4);
    CHECK(contradiction->location.has_block);
    CHECK(contradiction->location.block == 500);
}

// Mandated scenario 4: one physical block cross-referenced by two bit files.
void test_block_alias() {
    ScanResult result = scan(buildBlockAliasImage());
    CHECK(result.has(FindingCode::BlockAlias));
    CHECK(result.count(FindingCode::BlockAlias) == 1);
    CHECK(!result.has(FindingCode::SbmBlockFreeButReferenced));
    CHECK(!result.has(FindingCode::SbmXorMismatch));
    CHECK(result.bit_files.size() == 2);

    const Finding* alias = result.find(FindingCode::BlockAlias);
    CHECK(alias != nullptr);
    CHECK(alias->severity == Severity::Critical);
    CHECK(alias->detailNumber("owner_a") == 3001);
    CHECK(alias->detailNumber("owner_b") == 3002);
    CHECK(alias->detailText("owners") == "3001,3002");
    CHECK(alias->detailNumber("alias_start") == 702);
    CHECK(alias->detailNumber("alias_end") == 704);
    CHECK(alias->detailNumber("alias_blocks") == 2);
    CHECK(alias->location.block == 702);
}

void test_logical_page_monotonicity() {
    ScanResult bad = scan(buildMonotonicBadImage());
    CHECK(bad.has(FindingCode::BsrLogicalPageNotMonotonic));
    const Finding* mono = bad.find(FindingCode::BsrLogicalPageNotMonotonic);
    CHECK(mono != nullptr);
    CHECK(mono->detailNumber("previous_logical_page") == 10);
    CHECK(mono->detailNumber("current_logical_page") == 9);
    CHECK(mono->location.record_type == layout::kBsTypeXtnts);

    ScanResult good = scan(buildMonotonicGoodImage());
    CHECK(!good.has(FindingCode::BsrLogicalPageNotMonotonic));
    CHECK(good.findings.empty());
}

void test_physical_range_wraps_and_bounds() {
    ScanResult wrap = scan(buildWrapImage());
    CHECK(wrap.has(FindingCode::ExtentPhysicalWrap));
    CHECK(!wrap.has(FindingCode::ExtentOutOfVolume));
    const Finding* wrap_finding = wrap.find(FindingCode::ExtentPhysicalWrap);
    CHECK(wrap_finding != nullptr);
    CHECK(wrap_finding->detailNumber("vd_blk") ==
          std::numeric_limits<std::uint64_t>::max() - 7);

    ScanResult out = scan(buildOutOfVolumeImage());
    CHECK(out.has(FindingCode::ExtentOutOfVolume));
    CHECK(!out.has(FindingCode::ExtentPhysicalWrap));
    const Finding* out_finding = out.find(FindingCode::ExtentOutOfVolume);
    CHECK(out_finding != nullptr);
    CHECK(out_finding->detailNumber("end_block") == 1064);
    CHECK(out_finding->detailNumber("volume_blocks") == 1024);
}

void test_truncated_and_missing_inputs() {
    ScanResult null_scan = scanView(nullptr, 0);
    CHECK(!null_scan.ok);
    CHECK(null_scan.has(FindingCode::ImageTooShort));

    std::vector<std::uint8_t> tiny(10, 0xAB);
    ScanResult tiny_scan = scanBytes(tiny);
    CHECK(!tiny_scan.ok);
    CHECK(tiny_scan.has(FindingCode::ImageTooShort));

    ScanResult missing = scanFile("/nonexistent/advfs-gsb-image-does-not-exist.img");
    CHECK(!missing.ok);
    CHECK(missing.has(FindingCode::ReadFailed));
}

void test_low_level_scan_tables_api() {
    ImageBuilder builder(1, 1, 1, 4096);
    addFileMcell(builder, TableKind::Bmt, 0, 0, 9001, {{0, 700, 4}});
    addFileMcell(builder, TableKind::Bmt, 0, 1, 9002, {{0, 702, 2}});
    SbmWriter sbm_writer(builder, 0);
    sbm_writer.setRange(700, 704, true);
    sbm_writer.finalize(4096);
    builder.build();

    std::vector<std::uint8_t> rbmt_bytes = builder.tableBytes(TableKind::Rbmt);
    std::vector<std::uint8_t> bmt_bytes = builder.tableBytes(TableKind::Bmt);
    std::vector<std::uint8_t> sbm_bytes = builder.tableBytes(TableKind::Sbm);
    CHECK(rbmt_bytes.size() == layout::kPageSize);
    CHECK(bmt_bytes.size() == layout::kPageSize);
    CHECK(sbm_bytes.size() == layout::kPageSize);

    ScanResult result = scanTables(rbmt_bytes, bmt_bytes, sbm_bytes, 4096);
    CHECK(result.ok);
    CHECK(result.has(FindingCode::BlockAlias));
    CHECK(result.has(FindingCode::SbmXorMismatch) == false);
}

void test_kitchen_sink_reports_every_class_and_json() {
    const std::vector<std::uint8_t> image = buildKitchenSinkImage();
    ScanResult result = scanBytes(image);
    CHECK(result.ok);

    const char* expected_codes[] = {
        "SBM_XOR_MISMATCH",
        "MCID_OUT_OF_RANGE",
        "MCID_SELF_REFERENCE",
        "MCELL_CHAIN_CYCLE",
        "BSMRT_LEN_ZERO",
        "BSMRT_LEN_UNALIGNED",
        "BSMRT_RECORD_OVERRUN",
        "BSR_LOGICAL_PAGE_NOT_MONOTONIC",
        "EXTENT_PHYSICAL_WRAP",
        "EXTENT_OUT_OF_VOLUME",
        "SBM_BLOCK_FREE_BUT_REFERENCED",
        "BLOCK_ALIAS",
    };
    for (const char* name : expected_codes) {
        FindingCode code = FindingCode::Ok;
        CHECK(findingCodeFromName(name, code));
        CHECK(result.has(code));
        const std::string json = result.toJson(0);
        CHECK(json.find(name) != std::string::npos);
    }

    // Every finding carries a stable code name and a non-empty message.
    for (const Finding& finding : result.findings) {
        CHECK(!finding.code_name.empty());
        CHECK(!finding.message.empty());
        CHECK(finding.code_name == findingCodeName(finding.code));
    }

    // End-to-end file path through scanFile.
    {
        std::ofstream out("advfs_test_kitchen.img", std::ios::binary | std::ios::trunc);
        CHECK(out.good());
        out.write(reinterpret_cast<const char*>(image.data()),
                  static_cast<std::streamsize>(image.size()));
        out.close();
        ScanResult from_file = scanFile("advfs_test_kitchen.img");
        CHECK(from_file.ok);
        CHECK(from_file.has(FindingCode::McellChainCycle));
        CHECK(from_file.has(FindingCode::BlockAlias));
    }

    // Text report renders without throwing and mentions the headline codes.
    const std::string text = result.toText();
    CHECK(text.find("MCELL_CHAIN_CYCLE") != std::string::npos);
    CHECK(text.find("BLOCK_ALIAS") != std::string::npos);
}

} // namespace

int main() {
    std::printf("advfs static scanner unit tests (C++17)\n");
    std::printf("page=%u mcells/page=%u mcell_stride=%u payload_cap=%u\n\n",
                layout::kPageSize, layout::kMcellsPerPage, layout::kMcellStride,
                layout::kMcellPayloadCap);

    RUN_TEST(test_good_image_is_clean);
    RUN_TEST(test_all_four_record_types);
    RUN_TEST(test_mcell_chain_cycle);
    RUN_TEST(test_mcell_self_reference);
    RUN_TEST(test_mcid_out_of_range);
    RUN_TEST(test_bsmrt_length_faults);
    RUN_TEST(test_sbm_xor_failure);
    RUN_TEST(test_sbm_block_contradiction);
    RUN_TEST(test_block_alias);
    RUN_TEST(test_logical_page_monotonicity);
    RUN_TEST(test_physical_range_wraps_and_bounds);
    RUN_TEST(test_truncated_and_missing_inputs);
    RUN_TEST(test_low_level_scan_tables_api);
    RUN_TEST(test_kitchen_sink_reports_every_class_and_json);

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
