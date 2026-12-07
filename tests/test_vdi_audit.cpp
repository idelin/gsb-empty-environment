// test_vdi_audit.cpp - Unit tests for the VDI static audit component.
//
// Builds deterministic fixed / dynamic / differencing fixtures in $TMPDIR and
// mutates them to exercise every rejection / warning path. Uses a tiny
// self-contained test runner (no third-party framework; standard library only).

#include "vdi_audit/vdi_audit.hpp"
#include "vdi_fixture.hpp"

#include <exception>
#include <iostream>
#include <string>
#include <vector>

using namespace vdi_audit;
using namespace vdi_fixture;

namespace {

int g_failures = 0;
int g_checks = 0;
int g_runs = 0;

void checkFailed(const char* expression, const char* file, int line) {
    ++g_failures;
    std::cerr << "    CHECK failed: " << expression << " (" << file << ":"
              << line << ")\n";
}

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            checkFailed(#cond, __FILE__, __LINE__);                         \
        }                                                                    \
    } while (0)

#define CHECK_TRUE(cond) CHECK(cond)

bool expectCode(const VdiImageReport& report, Code code, Severity severity) {
    const Finding* finding = report.findFirst(code);
    if (finding == nullptr) {
        std::cerr << "    expected finding " << codeName(code)
                  << " but it was not produced\n";
        return false;
    }
    if (finding->severity != severity) {
        std::cerr << "    " << codeName(code) << " has severity "
                  << toString(finding->severity) << ", expected "
                  << toString(severity) << "\n";
        return false;
    }
    return true;
}

bool expectChainCode(const ChainReport& chain, Code code, Severity severity) {
    for (const Finding& finding : chain.findings) {
        if (finding.code == code) {
            if (finding.severity != severity) {
                std::cerr << "    chain " << codeName(code) << " severity "
                          << toString(finding.severity) << ", expected "
                          << toString(severity) << "\n";
                return false;
            }
            return true;
        }
    }
    std::cerr << "    expected chain finding " << codeName(code)
              << " but it was not produced\n";
    return false;
}

#define CHECK_CODE(report, code, severity)                                   \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!expectCode((report), (code), (severity))) {                     \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

#define CHECK_CHAIN_CODE(chain, code, severity)                              \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!expectChainCode((chain), (code), (severity))) {                 \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

VdiImageReport auditSpecFile(const Spec& spec, const Options& options = {}) {
    static const std::string directory = tempDirectory();
    std::string path = writeSpecFile(spec, directory);
    if (path.empty()) {
        std::cerr << "    failed to write fixture " << spec.name << "\n";
    }
    return auditFile(path, options);
}

VdiImageReport auditSpecBytes(const Spec& spec, const Options& options = {}) {
    std::vector<std::uint8_t> bytes = buildBytes(spec);
    return auditBytes(bytes, spec.name, options);
}

Spec baseSpec(std::string name, std::uint32_t type = 1) {
    Spec spec;
    spec.name = std::move(name);
    spec.imageType = type;
    configureGeometry(spec, 4, 4096);
    spec.createUuid = makeUuidFromSeed(/*seed=*/0x1000 + name.size());
    return spec;
}

// ---------------------------------------------------------------------------
// Test cases
// ---------------------------------------------------------------------------

void testUuidBasics() {
    Uuid zero;
    CHECK(zero.isNull());
    Uuid first = makeUuidFromSeed(42);
    Uuid second = makeUuidFromSeed(42);
    Uuid other = makeUuidFromSeed(43);
    CHECK(!first.isNull());
    CHECK(first == second);
    CHECK(first != other);
    std::string text = first.toString();
    CHECK(text.size() == 36);
    CHECK(text[8] == '-');
    CHECK(text[13] == '-');
    CHECK(text[18] == '-');
    CHECK(text[23] == '-');

    Spec spec = baseSpec("uuid");
    spec.createUuid = makeUuidFromSeed(12345);
    VdiImageReport report = auditSpecBytes(spec);
    CHECK(report.headerPresent);
    CHECK(report.header.createUuid == spec.createUuid);
    CHECK(report.header.parentUuid.isNull());
}

void testStaticFixedNormal() {
    Spec spec = baseSpec("fixed-normal", /*type=*/2);
    spec.identityBat = true; // [0,1,2,3], blocksAllocated == blocksInHdd

    VdiImageReport fileReport = auditSpecFile(spec);
    CHECK(fileReport.verdict == Verdict::kAccept);
    CHECK(fileReport.findings.empty());
    CHECK(fileReport.batLoaded);
    CHECK(fileReport.bat.size() == 4);
    CHECK(fileReport.bat[0] == 0);
    CHECK(fileReport.bat[3] == 3);
    CHECK(fileReport.header.imageType == 2);
    CHECK(fileReport.header.blocksAllocated == 4);
    CHECK(fileReport.header.diskSize == 16384);

    VdiImageReport bytesReport = auditSpecBytes(spec);
    CHECK(bytesReport.verdict == Verdict::kAccept);
    CHECK(bytesReport.findings.empty());
}

void testDynamicNormal() {
    Spec spec = baseSpec("dynamic-normal", /*type=*/1);
    spec.blocksInHdd = 8;
    spec.diskSize = 8ULL * 4096;
    spec.sectorsPerTrack = 64;
    spec.bat = {0, 1, 2, kVdiBatFree, kVdiBatFree,
                kVdiBatFree, kVdiBatFree, kVdiBatFree};
    // blocksAllocated is derived as 3 from the BAT.

    VdiImageReport report = auditSpecFile(spec);
    CHECK(report.verdict == Verdict::kAccept);
    CHECK(report.findings.empty());
    CHECK(report.header.blocksAllocated == 3);
    CHECK(report.bat.size() == 8);
}

void testDynamicLargeBlockNormal() {
    // Realistic 1 MiB blocks with a few allocated blocks.
    Spec spec = baseSpec("dynamic-1mib", 1);
    spec.blockSize = 1u << 20;
    spec.blocksInHdd = 4;
    spec.diskSize = 4ULL * (1u << 20);
    spec.sectorsPerTrack = static_cast<std::uint32_t>(spec.diskSize / 512);
    spec.bat = {0, 1, kVdiBatFree, kVdiBatFree};

    VdiImageReport report = auditSpecFile(spec);
    CHECK(report.verdict == Verdict::kAccept);
    CHECK(report.findings.empty());
    CHECK(report.header.blockSize == (1u << 20));
}

void testDifferentialChainNormal() {
    const std::string directory = tempDirectory();

    Spec base = baseSpec("chain-base", 1);
    base.createUuid = makeUuidFromSeed(2001);
    base.identityBat = true;
    std::string basePath = writeSpecFile(base, directory);

    Spec snap1 = baseSpec("chain-snap1", 3);
    snap1.createUuid = makeUuidFromSeed(2002);
    snap1.parentUuid = base.createUuid;
    snap1.bat = {0, kVdiBatFree, kVdiBatFree, kVdiBatFree};
    std::string snap1Path = writeSpecFile(snap1, directory);

    Spec current = baseSpec("chain-current", 3);
    current.createUuid = makeUuidFromSeed(2003);
    current.parentUuid = snap1.createUuid;
    current.bat = {0, 1, kVdiBatFree, kVdiBatFree};
    std::string currentPath = writeSpecFile(current, directory);

    CHECK(!basePath.empty());
    CHECK(!snap1Path.empty());
    CHECK(!currentPath.empty());

    VdiImageReport baseReport = auditFile(basePath);
    VdiImageReport snap1Report = auditFile(snap1Path);
    VdiImageReport currentReport = auditFile(currentPath);
    CHECK(baseReport.verdict == Verdict::kAccept);
    CHECK(snap1Report.verdict == Verdict::kAccept);
    CHECK(currentReport.verdict == Verdict::kAccept);

    std::vector<VdiImageReport> chainReports = {baseReport, snap1Report,
                                               currentReport};
    ChainReport chain = auditChain(chainReports);
    CHECK(chain.verdict == Verdict::kAccept);
    CHECK(chain.findings.empty());
    CHECK(chain.nodeCount == 3);
    CHECK(chain.maxDepth == 3);
    CHECK(chain.cycles.empty());

    AuditResult result = auditPaths({basePath, snap1Path, currentPath});
    CHECK(result.verdict == Verdict::kAccept);
    CHECK(result.chain.maxDepth == 3);
    CHECK(result.images.size() == 3);
}

void testLinkEdgeChain() {
    Spec root = baseSpec("link-root", 2);
    root.createUuid = makeUuidFromSeed(3001);
    root.identityBat = true;

    Spec middle = baseSpec("link-middle", 3);
    middle.createUuid = makeUuidFromSeed(3002);
    middle.linkUuid = root.createUuid; // dependency expressed via uuidLink
    middle.bat = {kVdiBatFree, kVdiBatFree, kVdiBatFree, kVdiBatFree};

    Spec leaf = baseSpec("link-leaf", 3);
    leaf.createUuid = makeUuidFromSeed(3003);
    leaf.parentUuid = middle.createUuid;
    leaf.bat = {0, kVdiBatFree, kVdiBatFree, kVdiBatFree};

    std::vector<VdiImageReport> reports = {auditSpecBytes(root),
                                           auditSpecBytes(middle),
                                           auditSpecBytes(leaf)};
    ChainReport chain = auditChain(reports);
    CHECK(chain.verdict == Verdict::kAccept);
    CHECK(chain.maxDepth == 3);
    CHECK(chain.findings.empty());
}

void testBadMagicAndSignature() {
    Spec corruptedMagic = baseSpec("bad-magic");
    corruptedMagic.patch = [](std::vector<std::uint8_t>& image) {
        image[kOffFileInfo] ^= 0xFFu;
    };
    VdiImageReport magicReport = auditSpecBytes(corruptedMagic);
    CHECK_CODE(magicReport, Code::kBadFileInfoMagic, Severity::kError);
    CHECK(magicReport.verdict == Verdict::kReject);

    Spec corruptedSignature = baseSpec("bad-signature");
    corruptedSignature.patch =
        [](std::vector<std::uint8_t>& image) {
            putU32(image, kOffSignature, 0x12345678u);
        };
    VdiImageReport sigReport = auditSpecBytes(corruptedSignature);
    CHECK_CODE(sigReport, Code::kBadSignature, Severity::kError);
    CHECK(sigReport.verdict == Verdict::kReject);

    std::vector<std::uint8_t> tiny(128, 0);
    VdiImageReport tinyReport = auditBytes(tiny, "tiny.vdi");
    CHECK_CODE(tinyReport, Code::kFileTooSmall, Severity::kError);
    CHECK(tinyReport.verdict == Verdict::kReject);

    VdiImageReport missingReport = auditFile("/nonexistent/vdi-audit/image.vdi");
    CHECK_CODE(missingReport, Code::kFileUnreadable, Severity::kError);
    CHECK(missingReport.verdict == Verdict::kReject);
}

void testBadVersion() {
    Spec major2 = baseSpec("bad-version-2");
    major2.version = 0x00020000u;
    VdiImageReport report = auditSpecBytes(major2);
    CHECK_CODE(report, Code::kUnsupportedVersion, Severity::kError);
    CHECK(report.verdict == Verdict::kReject);

    Spec v10 = baseSpec("bad-version-10");
    v10.version = 0x00010000u; // VDI 1.0 is outside the accepted v1.1 contract
    VdiImageReport report10 = auditSpecBytes(v10);
    CHECK_CODE(report10, Code::kUnsupportedVersion, Severity::kError);
}

void testBadHeaderSize() {
    Spec spec = baseSpec("bad-header-size");
    spec.headerSize = 1024;
    VdiImageReport report = auditSpecBytes(spec);
    CHECK_CODE(report, Code::kBadHeaderSize, Severity::kError);
    CHECK(report.verdict == Verdict::kReject);
}

void testGeometryWrapConflict() {
    // blocksInHdd * blockSize wraps to 2^32 in a 32-bit consumer while
    // diskSize claims 2^40; wide arithmetic must detect the contradiction.
    Spec spec;
    spec.name = "geom-wrap";
    spec.imageType = 1;
    spec.blockSize = 0x00010000u; // 65536
    spec.blocksInHdd = 0x00010000u;
    spec.diskSize = 0x0000010000000000ULL; // 2^40
    spec.cylinders = 1;
    spec.heads = 1;
    spec.sectorsPerTrack = 0; // disable legacy CHS cross-check
    spec.bat.assign(spec.blocksInHdd, kVdiBatFree);
    spec.createUuid = makeUuidFromSeed(7001);

    VdiImageReport report = auditSpecFile(spec);
    CHECK_CODE(report, Code::kGeometryDiskConflict, Severity::kError);
    CHECK(report.verdict == Verdict::kReject);
    const Finding* conflict = report.findFirst(Code::kGeometryDiskConflict);
    CHECK(conflict != nullptr);
    if (conflict != nullptr) {
        CHECK(conflict->message.find("0x00000000") != std::string::npos);
    }
}

void testGeometryZeroField() {
    Spec spec = baseSpec("geom-zero");
    spec.blockSize = 0;
    spec.diskSize = 4096;
    spec.sectorsPerTrack = 0;
    VdiImageReport report = auditSpecBytes(spec);
    CHECK_CODE(report, Code::kGeometryZeroField, Severity::kError);
    CHECK(report.verdict == Verdict::kReject);
}

void testGeometryCeilInvariantAccepted() {
    // diskSize is not a multiple of blockSize: ceil(diskSize/blockSize)==5
    // must be accepted (last logical block is partially backed).
    Spec spec;
    spec.name = "geom-ceil";
    spec.imageType = 1;
    spec.blockSize = 4096;
    spec.blocksInHdd = 5;
    spec.diskSize = 4ULL * 4096 + 100;
    spec.cylinders = 1;
    spec.heads = 1;
    spec.sectorsPerTrack = 0;
    spec.bat.assign(5, kVdiBatFree);
    spec.createUuid = makeUuidFromSeed(7002);

    VdiImageReport report = auditSpecBytes(spec);
    CHECK(report.verdict == Verdict::kAccept);
    CHECK(!report.hasCode(Code::kGeometryDiskConflict));
    CHECK(report.findings.empty());
}

void testAllocatedCountInvalid() {
    Spec spec = baseSpec("alloc-count");
    spec.blocksAllocated = spec.blocksInHdd + 10;
    VdiImageReport report = auditSpecBytes(spec);
    CHECK_CODE(report, Code::kAllocatedCountInvalid, Severity::kError);
    CHECK(report.verdict == Verdict::kReject);
}

void testBatSizeCap() {
    Spec spec = baseSpec("bat-cap");
    spec.blocksInHdd = 100000;
    spec.diskSize = 100000ULL * 4096;
    spec.sectorsPerTrack = static_cast<std::uint32_t>(spec.diskSize / 512);
    spec.bat.assign(100000, kVdiBatFree);
    Options options;
    options.maxBatEntries = 10;
    VdiImageReport report = auditSpecFile(spec, options);
    CHECK_CODE(report, Code::kBatTooLarge, Severity::kError);
    CHECK(!report.batLoaded);
    CHECK(report.verdict == Verdict::kReject);
}

void testRegionBatDataOverlap() {
    Spec spec = baseSpec("region-overlap");
    // BAT spans [512, 528); place the data area start at 520 inside the BAT.
    spec.offBlocks = kVdiHeaderSize;
    spec.offData = kVdiHeaderSize + 8;
    spec.bat = {kVdiBatFree, kVdiBatFree, kVdiBatFree, kVdiBatFree};

    VdiImageReport report = auditSpecFile(spec);
    CHECK_CODE(report, Code::kRegionBatDataOverlap, Severity::kError);
    CHECK(report.verdict == Verdict::kReject);
}

void testRegionHeaderBatOverlap() {
    Spec spec = baseSpec("header-bat-overlap");
    spec.offBlocks = 128; // inside the 512-byte header region
    spec.bat = {kVdiBatFree, kVdiBatFree, kVdiBatFree, kVdiBatFree};

    VdiImageReport report = auditSpecFile(spec);
    CHECK_CODE(report, Code::kRegionHeaderBatOverlap, Severity::kError);
    CHECK(report.verdict == Verdict::kReject);
}

void testRegionTruncation() {
    // Valid dynamic image, then point offData far beyond EOF.
    Spec dataSpec = baseSpec("data-trunc");
    dataSpec.bat = {0, 1, 2, kVdiBatFree};
    std::vector<std::uint8_t> bytes = buildBytes(dataSpec);
    putU32(bytes, kOffDataOffset, 200000);
    VdiImageReport dataReport = auditBytes(bytes, "data-trunc.vdi");
    CHECK_CODE(dataReport, Code::kRegionDataTruncated, Severity::kError);
    CHECK(dataReport.verdict == Verdict::kReject);

    // Inflate blocksInHdd so the declared BAT extends past EOF.
    Spec batSpec = baseSpec("bat-trunc");
    batSpec.bat = {0, 1, 2, kVdiBatFree};
    std::vector<std::uint8_t> batBytes = buildBytes(batSpec);
    putU32(batBytes, kOffBlocksInHdd, 100000);
    VdiImageReport batReport = auditBytes(batBytes, "bat-trunc.vdi");
    CHECK_CODE(batReport, Code::kRegionBatTruncated, Severity::kError);
    CHECK(batReport.verdict == Verdict::kReject);
}

void testBatOutOfBounds() {
    Spec spec = baseSpec("bat-oob");
    // Two non-free entries -> blocksAllocated derived as 2; physical 2 is OOB.
    spec.bat = {2, 0, kVdiBatFree, kVdiBatFree};

    VdiImageReport report = auditSpecFile(spec);
    CHECK_CODE(report, Code::kBatEntryOutOfBounds, Severity::kError);
    CHECK(report.verdict == Verdict::kReject);
    const Finding* oob = report.findFirst(Code::kBatEntryOutOfBounds);
    CHECK(oob != nullptr);
    if (oob != nullptr) {
        CHECK(oob->physicalBlock == 2);
        CHECK(oob->logicalBlock == 0);
    }

    Spec reserved = baseSpec("bat-oob-reserved");
    reserved.bat = {0xFFFFFFFEu, kVdiBatFree, kVdiBatFree, kVdiBatFree};
    VdiImageReport reservedReport = auditSpecFile(reserved);
    CHECK_CODE(reservedReport, Code::kBatEntryOutOfBounds, Severity::kError);
    CHECK(reservedReport.verdict == Verdict::kReject);
}

void testBatAliasWarningAndStrictPolicy() {
    Spec spec = baseSpec("bat-alias");
    // Logical 0 and logical 1 both reference physical 0.
    spec.bat = {0, 0, 1, kVdiBatFree};

    VdiImageReport report = auditSpecFile(spec);
    CHECK_CODE(report, Code::kBatAlias, Severity::kWarning);
    CHECK(!report.hasCode(Code::kBatEntryOutOfBounds));
    CHECK(report.verdict == Verdict::kWarn);
    const Finding* alias = report.findFirst(Code::kBatAlias);
    CHECK(alias != nullptr);
    if (alias != nullptr) {
        CHECK(alias->physicalBlock == 0);
        CHECK(alias->message.find("[0, 1]") != std::string::npos);
    }

    Options strict;
    strict.strictWarningsAsErrors = true;
    VdiImageReport strictReport = auditSpecFile(spec, strict);
    CHECK(strictReport.verdict == Verdict::kWarn); // raw severity verdict
    CHECK(effectiveVerdict(strictReport, strict) == Verdict::kReject);

    Options normal;
    CHECK(effectiveVerdict(report, normal) == Verdict::kWarn);
}

void testChainCycleMixedEdges() {
    Spec a = baseSpec("cycle-A", 3);
    a.createUuid = makeUuidFromSeed(4001);
    Spec b = baseSpec("cycle-B", 3);
    b.createUuid = makeUuidFromSeed(4002);
    Spec c = baseSpec("cycle-C", 3);
    c.createUuid = makeUuidFromSeed(4003);

    a.parentUuid = b.createUuid;  // A -> B via uuidParent
    b.parentUuid = c.createUuid;  // B -> C via uuidParent
    c.linkUuid = a.createUuid;    // C -> A via uuidLink

    std::vector<VdiImageReport> reports = {auditSpecBytes(a),
                                           auditSpecBytes(b),
                                           auditSpecBytes(c)};
    for (const VdiImageReport& report : reports) {
        CHECK(report.verdict == Verdict::kAccept); // image-level is clean
    }
    ChainReport chain = auditChain(reports);
    CHECK_CHAIN_CODE(chain, Code::kChainCycle, Severity::kError);
    CHECK(chain.verdict == Verdict::kReject);
    CHECK(!chain.cycles.empty());
    if (!chain.cycles.empty()) {
        const std::string& cycle = chain.cycles.front();
        CHECK(cycle.find(a.createUuid.toString()) != std::string::npos);
        CHECK(cycle.find(b.createUuid.toString()) != std::string::npos);
        CHECK(cycle.find(c.createUuid.toString()) != std::string::npos);
    }
}

void testChainDepthBoundary() {
    auto buildChainReports = [](std::uint32_t nodeCount) {
        std::vector<VdiImageReport> reports;
        Uuid previous;
        for (std::uint32_t i = 0; i < nodeCount; ++i) {
            Spec spec = baseSpec("depth-" + std::to_string(i),
                                  i == 0 ? 1u : 3u);
            spec.createUuid = makeUuidFromSeed(5000 + i);
            if (i > 0) {
                spec.parentUuid = previous;
            }
            spec.bat = {kVdiBatFree, kVdiBatFree, kVdiBatFree,
                        kVdiBatFree};
            reports.push_back(auditSpecBytes(spec));
            previous = spec.createUuid;
        }
        return reports;
    };

    Options limit16;
    limit16.maxChainDepth = 16;

    ChainReport exact = auditChain(buildChainReports(16), limit16);
    CHECK(exact.maxDepth == 16);
    CHECK(exact.verdict == Verdict::kAccept);
    CHECK(!exact.hasCode(Code::kChainDepthExceeded));

    ChainReport over = auditChain(buildChainReports(17), limit16);
    CHECK(over.maxDepth == 17);
    CHECK_CHAIN_CODE(over, Code::kChainDepthExceeded, Severity::kError);
    CHECK(over.verdict == Verdict::kReject);

    ChainReport deepDefault = auditChain(buildChainReports(24), Options{});
    CHECK_CHAIN_CODE(deepDefault, Code::kChainDepthExceeded, Severity::kError);

    Options generous;
    generous.maxChainDepth = 64;
    ChainReport deepOk = auditChain(buildChainReports(24), generous);
    CHECK(deepOk.maxDepth == 24);
    CHECK(deepOk.verdict == Verdict::kAccept);
}

void testChainMissingReference() {
    Spec root = baseSpec("missing-root");
    root.createUuid = makeUuidFromSeed(6001);
    Spec child = baseSpec("missing-child", 3);
    child.createUuid = makeUuidFromSeed(6002);
    child.parentUuid = makeUuidFromSeed(9999); // not in the chain set

    std::vector<VdiImageReport> reports = {auditSpecBytes(root),
                                           auditSpecBytes(child)};
    ChainReport chain = auditChain(reports);
    CHECK_CHAIN_CODE(chain, Code::kChainReferenceMissing, Severity::kError);
    CHECK(chain.verdict == Verdict::kReject);
    const Finding* missing = nullptr;
    for (const Finding& finding : chain.findings) {
        if (finding.code == Code::kChainReferenceMissing) {
            missing = &finding;
        }
    }
    CHECK(missing != nullptr);
    if (missing != nullptr) {
        CHECK(missing->uuid == child.parentUuid.toString());
    }
}

void testChainDuplicateUuid() {
    Spec first = baseSpec("dup-first");
    first.createUuid = makeUuidFromSeed(7001);
    Spec second = baseSpec("dup-second");
    second.createUuid = makeUuidFromSeed(7001); // same uuidCreate

    std::vector<VdiImageReport> reports = {auditSpecBytes(first),
                                           auditSpecBytes(second)};
    ChainReport chain = auditChain(reports);
    CHECK_CHAIN_CODE(chain, Code::kChainDuplicateUuid, Severity::kError);
    CHECK(chain.verdict == Verdict::kReject);
}

void testChainNullCreateUuid() {
    Spec spec = baseSpec("null-uuid");
    spec.createUuid = Uuid{};
    VdiImageReport report = auditSpecBytes(spec);
    std::vector<VdiImageReport> reports = {report};
    ChainReport chain = auditChain(reports);
    CHECK_CHAIN_CODE(chain, Code::kChainNullCreateUuid, Severity::kError);
}

void testTextRendering() {
    Spec alias = baseSpec("render-alias");
    alias.bat = {0, 0, kVdiBatFree, kVdiBatFree};
    VdiImageReport report = auditSpecBytes(alias);
    std::string text = formatReportText(report);
    CHECK(text.find("VDI_BAT_ALIAS") != std::string::npos);
    CHECK(text.find("WARNING") != std::string::npos);
    CHECK(text.find("verdict=WARN") != std::string::npos);

    Spec a = baseSpec("render-cycle-a", 3);
    a.createUuid = makeUuidFromSeed(8001);
    Spec b = baseSpec("render-cycle-b", 3);
    b.createUuid = makeUuidFromSeed(8002);
    b.parentUuid = a.createUuid;
    a.parentUuid = b.createUuid;
    ChainReport chain =
        auditChain({auditSpecBytes(a), auditSpecBytes(b)});
    std::string chainText = formatChainText(chain);
    CHECK(chainText.find("VDI_CHAIN_CYCLE") != std::string::npos);
    CHECK(chainText.find("cycle:") != std::string::npos);
}

} // namespace

int main() {
    std::cout << "VDI audit unit tests (C++17, standard library only)\n";

    struct TestEntry {
        const char* name;
        void (*function)();
    };
    const std::vector<TestEntry> tests = {
        {"uuid_basics", testUuidBasics},
        {"static_fixed_normal", testStaticFixedNormal},
        {"dynamic_normal", testDynamicNormal},
        {"dynamic_large_block_normal", testDynamicLargeBlockNormal},
        {"differential_chain_normal", testDifferentialChainNormal},
        {"link_edge_chain", testLinkEdgeChain},
        {"bad_magic_and_signature", testBadMagicAndSignature},
        {"bad_version", testBadVersion},
        {"bad_header_size", testBadHeaderSize},
        {"geometry_wrap_conflict", testGeometryWrapConflict},
        {"geometry_zero_field", testGeometryZeroField},
        {"geometry_ceil_invariant_accepted", testGeometryCeilInvariantAccepted},
        {"allocated_count_invalid", testAllocatedCountInvalid},
        {"bat_size_cap", testBatSizeCap},
        {"region_bat_data_overlap", testRegionBatDataOverlap},
        {"region_header_bat_overlap", testRegionHeaderBatOverlap},
        {"region_truncation", testRegionTruncation},
        {"bat_out_of_bounds", testBatOutOfBounds},
        {"bat_alias_warning_and_strict_policy",
         testBatAliasWarningAndStrictPolicy},
        {"chain_cycle_mixed_edges", testChainCycleMixedEdges},
        {"chain_depth_boundary", testChainDepthBoundary},
        {"chain_missing_reference", testChainMissingReference},
        {"chain_duplicate_uuid", testChainDuplicateUuid},
        {"chain_null_create_uuid", testChainNullCreateUuid},
        {"text_rendering", testTextRendering},
    };

    for (const TestEntry& test : tests) {
        ++g_runs;
        std::cout << "[ RUN  ] " << test.name << "\n";
        try {
            test.function();
        } catch (const std::exception& error) {
            ++g_failures;
            std::cerr << "    EXCEPTION in " << test.name << ": "
                      << error.what() << "\n";
        } catch (...) {
            ++g_failures;
            std::cerr << "    unknown exception in " << test.name << "\n";
        }
        std::cout << "[ DONE ] " << test.name << " (cumulative failures="
                  << g_failures << ")\n";
    }

    std::cout << "\n==== VDI audit tests: " << g_runs << " suites, "
              << g_checks << " checks, " << g_failures << " failures ====\n";
    return g_failures == 0 ? 0 : 1;
}
