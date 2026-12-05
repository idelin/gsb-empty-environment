// Self-contained unit tests for vmdk_audit. No external test framework.
// Build via CMake (see ../CMakeLists.txt) or build.sh.

#include "sample_builder.hpp"

#include <cstring>
#include <random>
#include <iostream>
#include <string>
#include <vector>

using namespace vmdk_audit;
using namespace vmdk_test;

namespace {

int g_checks = 0;
int g_failures = 0;
std::string g_currentTest;

void checkFailed(const char* file, int line, const std::string& expression) {
    ++g_failures;
    std::cout << "  [FAIL] " << g_currentTest << " " << file << ":" << line
              << " CHECK(" << expression << ")\n";
}

#define CHECK(condition)                                                                 \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(condition)) {                                                              \
            checkFailed(__FILE__, __LINE__, #condition);                                 \
        }                                                                                \
    } while (0)

#define CHECK_EQ(actual, expected)                                                       \
    do {                                                                                 \
        ++g_checks;                                                                      \
        auto actualValue = (actual);                                                     \
        auto expectedValue = (expected);                                                 \
        if (!(actualValue == expectedValue)) {                                           \
            ++g_failures;                                                                \
            std::cout << "  [FAIL] " << g_currentTest << " " << __FILE__ << ":"          \
                      << __LINE__ << " " << #actual << " (" << actualValue               \
                      << ") != " << #expected << " (" << expectedValue << ")\n";          \
        }                                                                                \
    } while (0)

void runTest(const char* name, void (*fn)()) {
    g_currentTest = name;
    std::cout << "[RUN] " << name << "\n";
    fn();
}

// ---------------------------------------------------------------------------
// Acceptance baseline: valid single-layer sparse image, zero false positives.
// ---------------------------------------------------------------------------
void testValidSingleZeroFalsePositive() {
    ImageFixture image = makeValidSingle();
    AuditReport report = auditBuffer(image.bytes);
    if (!report.issues.empty()) {
        std::cout << report.toText();
    }
    CHECK(report.verdict == Verdict::Admit);
    CHECK(report.admitted);
    CHECK(report.issues.empty());
    CHECK(report.header.magicOk);
    CHECK_EQ(report.header.version, 1u);
    CHECK_EQ(report.header.capacity, 4096ULL);
    CHECK_EQ(report.header.grainSize, 8ULL);
    CHECK_EQ(report.header.numGTEsPerGT, 512u);
    CHECK_EQ(report.header.gdOffset, 2ULL);
    CHECK_EQ(report.header.rgdOffset, 3ULL);
    CHECK_EQ(report.header.overHead, 8ULL);
    CHECK_EQ(report.grainAllocations, 3ULL);
    CHECK_EQ(report.aliasCount, 0ULL);
    CHECK(report.gtEntriesScanned >= 512);
    CHECK(report.toJson().find("\"verdict\": \"admit\"") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Acceptance baseline: valid two-layer parent/child snapshot chain.
// ---------------------------------------------------------------------------
void testValidTwoLayerChain() {
    ImageFixture parent = makeValidSingle(0x11111111u);
    ImageFixture child = makeValidChild(0x22222222u, 0x11111111u, "parent.vmdk");

    ParentChainTable table;
    table.entries.push_back(makeChainEntry(
        "parent.vmdk", 0x11111111u, kBaseParentCid, "",
        baseDescriptorText(0x11111111u)));

    AuditOptions options;
    options.chainTable = &table;
    AuditReport childReport = auditBuffer(child.bytes, options);
    if (!childReport.issues.empty()) {
        std::cout << childReport.toText();
    }
    CHECK(childReport.verdict == Verdict::Admit);
    CHECK(childReport.admitted);
    CHECK(childReport.issues.empty());
    CHECK_EQ(childReport.chain.validatedDepth, 1u);
    CHECK(!childReport.chain.walkedHints.empty());
    CHECK_EQ(childReport.chain.rootParentCid, 0x11111111u);

    AuditReport parentReport = auditBuffer(parent.bytes);
    CHECK(parentReport.verdict == Verdict::Admit);
    CHECK(parentReport.issues.empty());

    // The child alone (no table) still passes local descriptor checks.
    AuditReport standaloneChild = auditBuffer(child.bytes);
    CHECK(standaloneChild.verdict == Verdict::Admit);
    CHECK(standaloneChild.issues.empty());
}

// ---------------------------------------------------------------------------
// Malicious class 1: 64-bit multiplication overflow on offset*512.
// ---------------------------------------------------------------------------
void testOverflowOffsetMul64() {
    std::vector<uint8_t> image = makeOverflowOffset();
    AuditReport report = auditBuffer(image);
    const Issue* issue = report.findIssue(Code::OffsetMulOverflow);
    CHECK(issue != nullptr);
    if (issue != nullptr) {
        CHECK_EQ(issue->offset, static_cast<uint64_t>(layout::kOffDescriptorOffset));
        CHECK(issue->severity == Severity::Critical);
        CHECK(issue->type == "VMDK/ARITH/OFFSET_MUL64_OVERFLOW");
    }
    CHECK(report.verdict == Verdict::Reject);
}

void testArithmeticVariants() {
    {
        AuditReport report = auditBuffer(makeCapacityOverflow());
        const Issue* issue = report.findIssue(Code::CapacityMulOverflow);
        CHECK(issue != nullptr);
        if (issue != nullptr) {
            CHECK_EQ(issue->offset, static_cast<uint64_t>(layout::kOffCapacity));
        }
        CHECK(report.verdict == Verdict::Reject);
    }
    {
        AuditReport report = auditBuffer(makeGrainByteOverflow());
        const Issue* issue = report.findIssue(Code::GrainSizeMulOverflow);
        CHECK(issue != nullptr);
        if (issue != nullptr) {
            CHECK_EQ(issue->offset, static_cast<uint64_t>(layout::kOffGrainSize));
        }
        CHECK(report.hasCode(Code::GeometryOverflow));
        CHECK(report.verdict == Verdict::Reject);
    }
    for (uint64_t bad : {0ULL, 6ULL, 12ULL, 3ULL, 100ULL}) {
        AuditReport report = auditBuffer(makeGrainSizeInvalid(bad));
        const Issue* issue = report.findIssue(Code::GrainSizeInvalid);
        CHECK(issue != nullptr);
        if (issue != nullptr) {
            CHECK_EQ(issue->offset, static_cast<uint64_t>(layout::kOffGrainSize));
            CHECK_EQ(issue->sector, bad);
        }
        CHECK(report.verdict == Verdict::Reject);
    }
    {
        AuditReport report = auditBuffer(makeBadMagic());
        const Issue* issue = report.findIssue(Code::BadMagic);
        CHECK(issue != nullptr);
        if (issue != nullptr) {
            CHECK_EQ(issue->offset, 0ULL);
            CHECK_EQ(issue->sector, 0xDEADBEEFu);
        }
        CHECK(report.verdict == Verdict::Reject);
    }
}

// ---------------------------------------------------------------------------
// Malicious class 2: metadata/data region overlap.
// ---------------------------------------------------------------------------
void testGrainMetadataOverlap() {
    std::vector<uint8_t> image = makeOverlapDataMetadata();
    AuditReport report = auditBuffer(image);
    const Issue* issue = report.findIssue(Code::GrainOverlapsMetadata);
    CHECK(issue != nullptr);
    if (issue != nullptr) {
        // GT0 slot0 entry is at GT sector 4 * 512 + slot 0 * 4 = 2048.
        CHECK_EQ(issue->offset, 4ULL * kSectorSize);
        CHECK_EQ(issue->sector, 2ULL);
        CHECK(issue->detail.find("PrimaryGD") != std::string::npos);
    }
    CHECK(report.verdict == Verdict::Reject);
}

void testMetadataRegionOverlap() {
    std::vector<uint8_t> image = makeMetadataOverlap();
    AuditReport report = auditBuffer(image);
    const Issue* issue = report.findIssue(Code::MetadataRegionOverlap);
    CHECK(issue != nullptr);
    if (issue != nullptr) {
        // The colliding gdOffset field lives at header offset 56 (u64).
        CHECK_EQ(issue->offset, static_cast<uint64_t>(layout::kOffGdOffset));
    }
    CHECK(report.verdict == Verdict::Reject);
}

// ---------------------------------------------------------------------------
// Malicious class 3: GT physical block alias conflict.
// ---------------------------------------------------------------------------
void testGtEntryAlias() {
    std::vector<uint8_t> image = makeAlias();
    AuditReport report = auditBuffer(image);
    const Issue* issue = report.findIssue(Code::AliasedGrain);
    CHECK(issue != nullptr);
    if (issue != nullptr) {
        // Second aliasing entry: GT0 base 2048 + slot1*4 = 2052.
        CHECK_EQ(issue->offset, 4ULL * kSectorSize + 1ULL * 4);
        CHECK_EQ(issue->sector, 8ULL);
        CHECK(issue->detail.find("firstEvidenceOffset=2048") != std::string::npos);
    }
    CHECK(report.aliasCount >= 1);
    CHECK(report.verdict == Verdict::Reject);
}

// ---------------------------------------------------------------------------
// Malicious class 4: primary GD vs redundant RGD inconsistency.
// ---------------------------------------------------------------------------
void testGdRgdMismatch() {
    ImageFixture image = makeGdRgdMismatch();
    AuditReport report = auditBuffer(image.bytes);
    if (!report.findIssue(Code::GdRgdMismatch)) {
        std::cout << report.toText();
    }
    const Issue* issue = report.findIssue(Code::GdRgdMismatch);
    CHECK(issue != nullptr);
    if (issue != nullptr) {
        // RGD[0] entry at RGD sector 3 * 512 = 1536.
        CHECK_EQ(issue->offset, 3ULL * kSectorSize);
        CHECK_EQ(issue->sector, 8ULL);
        CHECK(issue->detail.find("primaryGD=4") != std::string::npos);
        CHECK(issue->detail.find("redundantRGD=8") != std::string::npos);
    }
    // The fixture is otherwise structurally sound.
    CHECK(!report.hasCode(Code::AliasedGrain));
    CHECK(!report.hasCode(Code::MetadataRegionOverlap));
    CHECK(!report.hasCode(Code::GrainOverlapsMetadata));
    CHECK(report.verdict == Verdict::Reject);
}

// ---------------------------------------------------------------------------
// Malicious class 5a: table-driven parent chain cycle.
// ---------------------------------------------------------------------------
void testChainCycle() {
    ImageFixture child =
        makeValidChild(0xaaaaaaaau, 0xbbbbbbbbu, "cycle_a.vmdk");
    const std::string descA =
        childDescriptorText(0xbbbbbbbbu, 0xccccccccu, "cycle_b.vmdk");
    const std::string descB =
        childDescriptorText(0xccccccccu, 0xbbbbbbbbu, "cycle_a.vmdk");

    ParentChainTable table;
    table.entries.push_back(
        makeChainEntry("cycle_a.vmdk", 0xbbbbbbbbu, 0xccccccccu,
                       "cycle_b.vmdk", descA));
    table.entries.push_back(
        makeChainEntry("cycle_b.vmdk", 0xccccccccu, 0xbbbbbbbbu,
                       "cycle_a.vmdk", descB));

    AuditOptions options;
    options.chainTable = &table;
    AuditReport report = auditBuffer(child.bytes, options);
    const Issue* issue = report.findIssue(Code::ChainCycle);
    CHECK(issue != nullptr);
    if (issue != nullptr) {
        CHECK(issue->source == "chain-table:cycle_b.vmdk");
        const std::size_t expectedOffset = findText(descB, "cycle_a.vmdk");
        CHECK(expectedOffset != std::string::npos);
        CHECK_EQ(issue->offset, static_cast<uint64_t>(expectedOffset));
    }
    CHECK(report.verdict == Verdict::Reject);
}

// Malicious class 5b: single-descriptor CID self reference.
void testChainSelfReference() {
    ImageFixture image = makeSelfLoop();
    AuditReport report = auditBuffer(image.bytes);
    const Issue* issue = report.findIssue(Code::ChainSelfReference);
    CHECK(issue != nullptr);
    if (issue != nullptr) {
        const std::size_t expectedOffset = findLineValueOffset(image.bytes, "parentCID");
        CHECK(expectedOffset != std::string::npos);
        CHECK_EQ(issue->offset, static_cast<uint64_t>(expectedOffset));
    }
    CHECK(report.verdict == Verdict::Reject);
}

// Malicious class 5c: chain depth exceeds the safe limit (precise small cap).
void testChainTooDeepPrecise() {
    ImageFixture child = makeValidChild(0xaaaa0001u, 0x1000u, "deep_a.vmdk");
    const std::string descA =
        childDescriptorText(0x1000u, 0x2001u, "deep_b.vmdk");
    const std::string descB =
        childDescriptorText(0x2001u, kBaseParentCid, "");

    ParentChainTable table;
    table.entries.push_back(
        makeChainEntry("deep_a.vmdk", 0x1000u, 0x2001u, "deep_b.vmdk", descA));
    table.entries.push_back(
        makeChainEntry("deep_b.vmdk", 0x2001u, kBaseParentCid, "", descB));

    AuditOptions options;
    options.chainTable = &table;
    options.maxChainDepth = 1;
    AuditReport report = auditBuffer(child.bytes, options);
    const Issue* issue = report.findIssue(Code::ChainTooDeep);
    CHECK(issue != nullptr);
    if (issue != nullptr) {
        CHECK(issue->source == "chain-table:deep_a.vmdk");
        const std::size_t expectedOffset = findText(descA, "deep_b.vmdk");
        CHECK_EQ(issue->offset, static_cast<uint64_t>(expectedOffset));
    }
    CHECK(report.verdict == Verdict::Reject);
}

// Default safety cap (32 hops) on a 40-node linear chain.
void testChainTooDeepDefaultCap() {
    ImageFixture child = makeValidChild(0xaaaa0000u, 0x1000u, "chain_0.vmdk");
    ParentChainTable table;
    for (int i = 0; i < 40; ++i) {
        const std::string hint = "chain_" + std::to_string(i) + ".vmdk";
        const uint32_t cid = 0x1000u + static_cast<uint32_t>(i);
        const uint32_t parentCid =
            (i == 39) ? kBaseParentCid : 0x1000u + static_cast<uint32_t>(i + 1);
        const std::string parentHint =
            (i == 39) ? std::string()
                      : "chain_" + std::to_string(i + 1) + ".vmdk";
        const std::string desc = childDescriptorText(cid, parentCid, parentHint);
        table.entries.push_back(
            makeChainEntry(hint, cid, parentCid, parentHint, desc));
    }
    AuditOptions options;
    options.chainTable = &table; // maxChainDepth stays default 32
    AuditReport report = auditBuffer(child.bytes, options);
    CHECK(report.hasCode(Code::ChainTooDeep));
    CHECK(!report.hasCode(Code::ChainCycle));
    CHECK(report.verdict == Verdict::Reject);
}

void testChainCidMismatch() {
    ImageFixture child = makeValidChild(0x22222222u, 0xdeadbeefu, "parent.vmdk");
    ParentChainTable table;
    table.entries.push_back(makeChainEntry(
        "parent.vmdk", 0x11111111u, kBaseParentCid, "",
        baseDescriptorText(0x11111111u)));
    AuditOptions options;
    options.chainTable = &table;
    AuditReport report = auditBuffer(child.bytes, options);
    const Issue* issue = report.findIssue(Code::ChainCidMismatch);
    CHECK(issue != nullptr);
    if (issue != nullptr) {
        const std::size_t expectedOffset = findLineValueOffset(child.bytes, "parentCID");
        CHECK_EQ(issue->offset, static_cast<uint64_t>(expectedOffset));
    }
    CHECK(report.verdict == Verdict::Reject);
}

void testChainParentMissingIsWarning() {
    ImageFixture child = makeValidChild(0x22222222u, 0x11111111u, "ghost.vmdk");
    ParentChainTable table; // empty table
    AuditOptions options;
    options.chainTable = &table;
    AuditReport report = auditBuffer(child.bytes, options);
    CHECK(report.hasCode(Code::ChainParentMissing));
    CHECK(report.verdict == Verdict::Review);
    CHECK(!report.admitted);
}

// ---------------------------------------------------------------------------
// Malicious class 6: path traversal in parentFileNameHint (slash + backslash).
// ---------------------------------------------------------------------------
void testPathTraversal() {
    ImageFixture image = makePathTraversal("../../../../etc/passwd");
    AuditReport report = auditBuffer(image.bytes);
    const Issue* issue = report.findIssue(Code::ChainPathTraversal);
    CHECK(issue != nullptr);
    if (issue != nullptr) {
        const std::size_t expected = findSubstr(image.bytes, "../../../../etc/passwd");
        CHECK(expected != std::string::npos);
        CHECK_EQ(issue->offset, static_cast<uint64_t>(expected));
        CHECK(issue->type == "VMDK/CHAIN/PATH_TRAVERSAL");
    }
    CHECK(report.verdict == Verdict::Reject);

    ImageFixture windows = makePathTraversal("..\\..\\windows\\system32\\config\\SAM");
    AuditReport windowsReport = auditBuffer(windows.bytes);
    const Issue* windowsIssue = windowsReport.findIssue(Code::ChainPathTraversal);
    CHECK(windowsIssue != nullptr);
    if (windowsIssue != nullptr) {
        const std::size_t expected =
            findSubstr(windows.bytes, "..\\..\\windows\\system32\\config\\SAM");
        CHECK_EQ(windowsIssue->offset, static_cast<uint64_t>(expected));
    }
    CHECK(windowsReport.verdict == Verdict::Reject);

    ImageFixture encoded = makePathTraversal("%2e%2e/%2e%2e/etc/shadow");
    AuditReport encodedReport = auditBuffer(encoded.bytes);
    CHECK(encodedReport.hasCode(Code::ChainPathTraversal));
    CHECK(encodedReport.verdict == Verdict::Reject);
}

// ---------------------------------------------------------------------------
// Callback reader path (read-only random-access callback adapter).
// ---------------------------------------------------------------------------
void testCallbackReader() {
    ImageFixture image = makeValidSingle();
    AuditReport report = auditCallback(
        image.bytes.size(),
        [&](uint64_t offset, void* destination, std::size_t length) -> bool {
            if (offset + length > image.bytes.size()) {
                return false;
            }
            std::memcpy(destination, image.bytes.data() + offset, length);
            return true;
        });
    CHECK(report.verdict == Verdict::Admit);
    CHECK(report.issues.empty());
}

void testReportSerialization() {
    AuditReport report = auditBuffer(makeAlias());
    const std::string json = report.toJson();
    CHECK(json.find("\"code\": \"GT_ENTRY_ALIAS\"") != std::string::npos);
    CHECK(json.find("\"type\": \"VMDK/TABLE/GT_ENTRY_ALIAS\"") !=
          std::string::npos);
    CHECK(json.find("\"verdict\": \"reject\"") != std::string::npos);
    CHECK(json.find("\"offset\": 2052") != std::string::npos);
    const std::string text = report.toText();
    CHECK(text.find("GT_ENTRY_ALIAS") != std::string::npos);
    CHECK(text.find("2052") != std::string::npos);
}

// Deterministic robustness fuzz: truncations, byte mutations, extreme header
// fields and fully random buffers. The auditor must always return a report
// (memory safety is additionally checked under ASan/UBSan).
void runFuzz() {
    std::mt19937_64 rng(0x564D444B2026ull);
    const std::vector<uint8_t> validImage = makeValidSingle().bytes;
    const std::vector<std::vector<uint8_t>> malicious = {
        makeOverflowOffset(),
        makeCapacityOverflow(),
        makeGrainByteOverflow(),
        makeGrainSizeInvalid(12),
        makeOverlapDataMetadata(),
        makeMetadataOverlap(),
        makeAlias(),
        makeGdRgdMismatch().bytes,
        makeSelfLoop().bytes,
        makePathTraversal().bytes,
    };

    const size_t iterations = 4000;
    for (size_t iteration = 0; iteration < iterations; ++iteration) {
        std::vector<uint8_t> buffer;
        const unsigned kind = static_cast<unsigned>(rng() % 5);
        if (kind == 0) {
            const size_t length = static_cast<size_t>(rng() % (validImage.size() + 1));
            buffer.assign(validImage.begin(), validImage.begin() + length);
        } else if (kind == 1) {
            buffer = validImage;
            const unsigned mutations = 1 + static_cast<unsigned>(rng() % 10);
            for (unsigned m = 0; m < mutations; ++m) {
                const size_t position = static_cast<size_t>(rng() % buffer.size());
                buffer[position] = static_cast<uint8_t>(rng() & 0xFFu);
            }
            if (rng() % 2 == 0 && buffer.size() >= layout::kOffCompressAlgorithm + 2) {
                const size_t fieldOffsets[] = {
                    layout::kOffCapacity, layout::kOffGrainSize,
                    layout::kOffDescriptorOffset, layout::kOffDescriptorSize,
                    layout::kOffRgdOffset, layout::kOffGdOffset,
                    layout::kOffOverHead};
                const size_t offset = fieldOffsets[rng() % 7];
                putLe64(buffer, offset, rng());
            }
        } else if (kind == 2) {
            const size_t length = static_cast<size_t>(rng() % 8192);
            buffer.resize(length);
            for (uint8_t& byte : buffer) {
                byte = static_cast<uint8_t>(rng() & 0xFFu);
            }
        } else if (kind == 3) {
            buffer = malicious[rng() % malicious.size()];
            const unsigned mutations = 1 + static_cast<unsigned>(rng() % 6);
            for (unsigned m = 0; m < mutations; ++m) {
                const size_t position = static_cast<size_t>(rng() % buffer.size());
                buffer[position] = static_cast<uint8_t>(rng() & 0xFFu);
            }
        } else {
            buffer = validImage;
            const size_t length = static_cast<size_t>(rng() % buffer.size());
            buffer.resize(length);
        }

        AuditReport report = auditBuffer(buffer);
        CHECK(report.verdict == Verdict::Admit ||
              report.verdict == Verdict::Review ||
              report.verdict == Verdict::Reject);
    }
    std::cout << "[FUZZ] completed " << iterations << " deterministic iterations "
                 "without a crash\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 3 && std::string(argv[1]) == "--dump") {
        return dumpAllSamples(argv[2]);
    }
    if (argc >= 2 && std::string(argv[1]) == "--fuzz") {
        runFuzz();
        std::cout << "\n== fuzz checks=" << g_checks
                  << " failures=" << g_failures << " ==\n";
        return g_failures == 0 ? 0 : 1;
    }

    std::cout << "== vmdk_audit self-contained unit tests ==\n";

    runTest("valid-single-zero-false-positive", testValidSingleZeroFalsePositive);
    runTest("valid-two-layer-chain-zero-false-positive", testValidTwoLayerChain);
    runTest("mal-overflow-offset-mul64", testOverflowOffsetMul64);
    runTest("arithmetic-variants-and-bad-magic", testArithmeticVariants);
    runTest("mal-grain-metadata-overlap", testGrainMetadataOverlap);
    runTest("mal-metadata-region-overlap", testMetadataRegionOverlap);
    runTest("mal-gt-entry-alias", testGtEntryAlias);
    runTest("mal-gd-rgd-mismatch", testGdRgdMismatch);
    runTest("mal-chain-cycle-table", testChainCycle);
    runTest("mal-chain-self-reference", testChainSelfReference);
    runTest("mal-chain-too-deep-precise", testChainTooDeepPrecise);
    runTest("mal-chain-too-deep-default-cap", testChainTooDeepDefaultCap);
    runTest("chain-cid-mismatch", testChainCidMismatch);
    runTest("chain-parent-missing-warning", testChainParentMissingIsWarning);
    runTest("mal-path-traversal", testPathTraversal);
    runTest("callback-reader", testCallbackReader);
    runTest("report-serialization", testReportSerialization);

    std::cout << "\n== summary: checks=" << g_checks
              << " failures=" << g_failures << " ==\n";
    if (g_failures == 0) {
        std::cout << "ALL TESTS PASSED\n";
    }
    return g_failures == 0 ? 0 : 1;
}
