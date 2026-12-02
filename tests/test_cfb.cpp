#include "cfb/CfbInspector.h"
#include "cfb_image_builder.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                                 \
    do {                                                                           \
        ++g_checks;                                                                \
        if (!(cond)) {                                                             \
            ++g_failures;                                                          \
            std::printf("  [FAIL] %s:%d CHECK(%s)\n", __FILE__, __LINE__, #cond); \
        }                                                                          \
    } while (0)

#define CHECK_EQ(a, b)                                                                 \
    do {                                                                              \
        auto cfb_check_a = (a);                                                       \
        auto cfb_check_b = (b);                                                       \
        ++g_checks;                                                                   \
        if (!(cfb_check_a == cfb_check_b)) {                                          \
            ++g_failures;                                                             \
            std::printf("  [FAIL] %s:%d CHECK_EQ(%s, %s): %llu != %llu\n",           \
                        __FILE__, __LINE__, #a, #b,                                   \
                        static_cast<unsigned long long>(cfb_check_a),                 \
                        static_cast<unsigned long long>(cfb_check_b));                \
        }                                                                             \
    } while (0)

#define RUN_TEST(fn)                                  \
    do {                                              \
        std::printf("[ RUN  ] %s\n", #fn);           \
        fn();                                         \
        std::printf("[ DONE ] %s\n", #fn);           \
    } while (0)

using cfb_test::BuiltImage;
using cfb_test::Node;
using cfb_test::patternBytes;

Node standardRoot() {
    Node root;
    root.children.push_back(
        Node::streamNode("hello.txt",
                          std::vector<uint8_t>({'H', 'e', 'l', 'l', 'o', ' ',
                                                'C', 'F', 'B', '!'})));
    Node reports = Node::storageNode(
        "Reports",
        {Node::streamNode("q1.xls", patternBytes(2000, 0x11)),
         Node::storageNode("Sub",
                           {Node::streamNode("deep.doc",
                                             patternBytes(70, 0x22))})});
    root.children.push_back(reports);
    root.children.push_back(
        Node::streamNode("big.dat", patternBytes(5000, 0x33)));
    root.children.push_back(Node::streamNode("empty.txt", {}));
    return root;
}

const cfb::CfbEntryInfo* mustEntry(const cfb::CfbReport& report,
                                   const std::string& path) {
    const cfb::CfbEntryInfo* entry = report.entryByPath(path);
    if (entry == nullptr) {
        std::printf("  [FAIL] missing entry path '%s'\n", path.c_str());
        ++g_failures;
    }
    return entry;
}

void test_valid_v3() {
    BuiltImage img = cfb_test::buildCfbImage(standardRoot(), 3);
    cfb::CfbReport report = cfb::CfbInspector::inspect(img.bytes);
    if (!report.clean()) {
        std::printf("%s\n", report.formatText().c_str());
    }
    CHECK(report.headerParsed);
    CHECK(report.clean());
    CHECK_EQ(report.findings.size(), 0u);
    CHECK_EQ(report.header.majorVersion, 3u);
    CHECK_EQ(report.header.sectorShift, 9u);
    CHECK_EQ(report.header.sectorSize, 512u);
    CHECK_EQ(report.header.miniSectorSize, 64u);
    CHECK_EQ(report.header.miniStreamCutoffSize, 4096u);
    CHECK_EQ(report.header.numDirectorySectors, 0u);

    const std::vector<uint8_t> hello = {'H', 'e', 'l', 'l', 'o', ' ',
                                        'C', 'F', 'B', '!'};
    const cfb::CfbEntryInfo* helloEntry = mustEntry(report, "/hello.txt");
    if (helloEntry) {
        CHECK(helloEntry->reachable);
        CHECK(helloEntry->dataComplete);
        CHECK(helloEntry->data == hello);
        CHECK_EQ(helloEntry->size, 10u);
    }
    const cfb::CfbEntryInfo* q1 = mustEntry(report, "/Reports/q1.xls");
    if (q1) {
        CHECK(q1->reachable);
        CHECK(q1->dataComplete);
        CHECK(q1->data == patternBytes(2000, 0x11));
    }
    const cfb::CfbEntryInfo* deep = mustEntry(report, "/Reports/Sub/deep.doc");
    if (deep) {
        CHECK(deep->reachable);
        CHECK(deep->dataComplete);
        CHECK(deep->data == patternBytes(70, 0x22));
    }
    const cfb::CfbEntryInfo* big = mustEntry(report, "/big.dat");
    if (big) {
        CHECK(big->reachable);
        CHECK(big->dataComplete);
        CHECK(big->data == patternBytes(5000, 0x33));
    }
    const cfb::CfbEntryInfo* empty = mustEntry(report, "/empty.txt");
    if (empty) {
        CHECK(empty->reachable);
        CHECK(empty->data.empty());
        CHECK(empty->dataComplete);
    }
    const cfb::CfbEntryInfo* root = mustEntry(report, "/");
    if (root) {
        CHECK(root->isRoot);
        CHECK_EQ(root->objectType, 5u);
        CHECK(root->reachable);
    }
    for (const cfb::CfbEntryInfo& entry : report.entries) {
        CHECK(entry.reachable);
    }
    CHECK_EQ(report.entries.size(), 8u);
}

void test_valid_v4() {
    BuiltImage img = cfb_test::buildCfbImage(standardRoot(), 4);
    cfb::CfbReport report = cfb::CfbInspector::inspect(img.bytes);
    if (!report.clean()) {
        std::printf("%s\n", report.formatText().c_str());
    }
    CHECK(report.clean());
    CHECK_EQ(report.findings.size(), 0u);
    CHECK_EQ(report.header.majorVersion, 4u);
    CHECK_EQ(report.header.sectorShift, 12u);
    CHECK_EQ(report.header.sectorSize, 4096u);

    const cfb::CfbEntryInfo* q1 = mustEntry(report, "/Reports/q1.xls");
    if (q1) {
        CHECK(q1->dataComplete);
        CHECK(q1->data == patternBytes(2000, 0x11));
    }
    const cfb::CfbEntryInfo* big = mustEntry(report, "/big.dat");
    if (big) {
        CHECK(big->dataComplete);
        CHECK(big->data == patternBytes(5000, 0x33));
    }
    const cfb::CfbEntryInfo* deep = mustEntry(report, "/Reports/Sub/deep.doc");
    if (deep) {
        CHECK(deep->dataComplete);
        CHECK(deep->data == patternBytes(70, 0x22));
    }
    for (const cfb::CfbEntryInfo& entry : report.entries) {
        CHECK(entry.reachable);
    }
}

void test_header_attacks() {
    BuiltImage sigImg = cfb_test::buildCfbImage(standardRoot(), 3);
    std::fill(sigImg.bytes.begin(), sigImg.bytes.begin() + 8, 0x00);
    cfb::CfbReport sigReport = cfb::CfbInspector::inspect(sigImg.bytes);
    CHECK(sigReport.hasDefect(CfbDefect::BadSignature));

    std::vector<uint8_t> tiny(200, 0xD0);
    cfb::CfbReport tinyReport = cfb::CfbInspector::inspect(tiny);
    CHECK(tinyReport.hasDefect(CfbDefect::HeaderTooShort));

    cfb::CfbReport emptyReport = cfb::CfbInspector::inspect(nullptr, 0);
    CHECK(emptyReport.hasDefect(CfbDefect::InputEmpty));

    BuiltImage boImg = cfb_test::buildCfbImage(standardRoot(), 3);
    boImg.write16(0x1C, 0x1234);
    cfb::CfbReport boReport = cfb::CfbInspector::inspect(boImg.bytes);
    CHECK(boReport.hasDefect(CfbDefect::BadByteOrder));

    BuiltImage miniShiftImg = cfb_test::buildCfbImage(standardRoot(), 3);
    miniShiftImg.write16(0x20, 5);
    cfb::CfbReport miniShiftReport =
        cfb::CfbInspector::inspect(miniShiftImg.bytes);
    CHECK(miniShiftReport.hasDefect(CfbDefect::MiniSectorShiftInvalid));

    BuiltImage cutoffImg = cfb_test::buildCfbImage(standardRoot(), 3);
    cutoffImg.write32(0x38, 1024);
    cfb::CfbReport cutoffReport =
        cfb::CfbInspector::inspect(cutoffImg.bytes);
    CHECK(cutoffReport.hasDefect(CfbDefect::MiniCutoffInvalid));
    CHECK(cutoffReport.hasDefect(CfbDefect::MiniCutoffInvalid));

    BuiltImage dirCountImg = cfb_test::buildCfbImage(standardRoot(), 3);
    dirCountImg.write32(0x28, 1);
    cfb::CfbReport dirCountReport =
        cfb::CfbInspector::inspect(dirCountImg.bytes);
    CHECK(dirCountReport.hasDefect(CfbDefect::DirectorySectorsV3NonZero));

    BuiltImage reservedImg = cfb_test::buildCfbImage(standardRoot(), 3);
    reservedImg.write8(0x25, 0xAB);
    cfb::CfbReport reservedReport =
        cfb::CfbInspector::inspect(reservedImg.bytes);
    CHECK(reservedReport.hasDefect(CfbDefect::HeaderReservedNonZero));
}

void test_version_shift_mixing() {
    BuiltImage v3 = cfb_test::buildCfbImage(standardRoot(), 3);
    v3.write16(0x1A, 4);
    cfb::CfbReport r1 = cfb::CfbInspector::inspect(v3.bytes);
    CHECK(r1.hasDefect(CfbDefect::VersionShiftMismatch));
    CHECK_EQ(r1.countDefect(CfbDefect::VersionShiftMismatch), 1u);
    const cfb::CfbEntryInfo* big = r1.entryByPath("/big.dat");
    CHECK(big != nullptr);
    if (big) {
        CHECK(big->data == patternBytes(5000, 0x33));
    }

    BuiltImage v4 = cfb_test::buildCfbImage(standardRoot(), 4);
    v4.write16(0x1A, 3);
    cfb::CfbReport r2 = cfb::CfbInspector::inspect(v4.bytes);
    CHECK(r2.hasDefect(CfbDefect::VersionShiftMismatch));
    const cfb::CfbEntryInfo* big4 = r2.entryByPath("/big.dat");
    CHECK(big4 != nullptr);
    if (big4) {
        CHECK(big4->data == patternBytes(5000, 0x33));
    }

    BuiltImage mixedShift = cfb_test::buildCfbImage(standardRoot(), 3);
    mixedShift.write16(0x1E, 12);
    cfb::CfbReport r3 = cfb::CfbInspector::inspect(mixedShift.bytes);
    CHECK(r3.hasDefect(CfbDefect::VersionShiftMismatch));
}

void test_fat_chain_loop() {
    Node root;
    root.children.push_back(
        Node::streamNode("loop.dat", patternBytes(5000, 0x44)));
    BuiltImage img = cfb_test::buildCfbImage(root, 3);
    int idx = img.indexOf("/loop.dat");
    uint32_t start = img.startOf("/loop.dat");
    CHECK(idx >= 0);
    CHECK(start != cfb_test::kNoStream);
    img.setFatEntry(start, start);

    cfb::CfbReport report = cfb::CfbInspector::inspect(img.bytes);
    const std::vector<const cfb::CfbFinding*> cycles =
        report.findingsOf(CfbDefect::FatChainSelfReference);
    CHECK(!cycles.empty());
    if (!cycles.empty()) {
        CHECK_EQ(cycles.front()->sector, start);
        CHECK_EQ(cycles.front()->entryIndex, idx);
        CHECK(cycles.front()->path.find("/loop.dat") != std::string::npos);
    }
    CHECK(report.hasDefect(CfbDefect::FatChainCycle) ||
          report.hasDefect(CfbDefect::FatChainSelfReference));
}

void test_fat_chain_too_short() {
    Node root;
    root.children.push_back(
        Node::streamNode("short.dat", patternBytes(5000, 0x55)));
    BuiltImage img = cfb_test::buildCfbImage(root, 3);
    int idx = img.indexOf("/short.dat");
    uint32_t start = img.startOf("/short.dat");
    img.setFatEntry(start, cfb_test::kEndOfChain);

    cfb::CfbReport report = cfb::CfbInspector::inspect(img.bytes);
    const std::vector<const cfb::CfbFinding*> shortFindings =
        report.findingsOf(CfbDefect::FatChainTooShort);
    CHECK(!shortFindings.empty());
    if (!shortFindings.empty()) {
        CHECK_EQ(shortFindings.front()->entryIndex, idx);
        CHECK(shortFindings.front()->path.find("/short.dat") !=
              std::string::npos);
        CHECK_EQ(shortFindings.front()->value, 5000u);
    }
}

void test_difat_out_of_bounds_and_reserved() {
    BuiltImage img = cfb_test::buildCfbImage(standardRoot(), 3);
    img.write32(0x4C, 0x000BEEFu);
    cfb::CfbReport report = cfb::CfbInspector::inspect(img.bytes);
    const auto oob = report.findingsOf(CfbDefect::DifatSectorOutOfRange);
    CHECK(!oob.empty());
    if (!oob.empty()) {
        CHECK_EQ(oob.front()->sector, 0x000BEEFu);
    }

    BuiltImage reservedImg = cfb_test::buildCfbImage(standardRoot(), 3);
    reservedImg.write32(0x4C + 4, 0xFFFFFFFBu);
    cfb::CfbReport reservedReport =
        cfb::CfbInspector::inspect(reservedImg.bytes);
    const auto bad = reservedReport.findingsOf(CfbDefect::DifatIllegalReference);
    CHECK(!bad.empty());
    if (!bad.empty()) {
        CHECK_EQ(bad.front()->sector, 0xFFFFFFFBu);
    }
    CHECK(reservedReport.clean() == false);
}

void test_difat_chain_cycle() {
    Node root;
    root.children.push_back(
        Node::streamNode("t.txt", std::vector<uint8_t>{'d', 'a', 't', 'a'}));
    BuiltImage img = cfb_test::buildCfbImage(root, 3);
    uint32_t difatSid = img.allocSector();
    uint32_t slots = img.sectorSize / 4;
    size_t offset = img.sectorOffset(difatSid);
    for (uint32_t i = 0; i < slots; ++i) {
        img.write32(offset + 4u * i, cfb_test::kFreeSect);
    }
    img.write32(offset + 4u * (slots - 1), difatSid);
    img.write32(0x44, difatSid);
    img.write32(0x48, 1);
    img.setFatEntry(difatSid, cfb_test::kDifSect);

    cfb::CfbReport report = cfb::CfbInspector::inspect(img.bytes);
    const auto cycles = report.findingsOf(CfbDefect::DifatChainCycle);
    CHECK(!cycles.empty());
    if (!cycles.empty()) {
        CHECK_EQ(cycles.front()->sector, difatSid);
    }
    CHECK(report.hasDefect(CfbDefect::DifatChainSelfReference));
}

void test_shared_physical_sector_dual_view() {
    Node root;
    root.children.push_back(
        Node::streamNode("alpha.bin", patternBytes(4096, 0xAA)));
    root.children.push_back(
        Node::streamNode("beta.bin", patternBytes(4096, 0xBB)));
    BuiltImage img = cfb_test::buildCfbImage(root, 3);
    int betaIdx = img.indexOf("/beta.bin");
    uint32_t alphaStart = img.startOf("/alpha.bin");
    CHECK(betaIdx >= 0);
    CHECK(alphaStart != cfb_test::kNoStream);
    img.patchEntry32(betaIdx, 0x74, alphaStart);

    cfb::CfbReport report = cfb::CfbInspector::inspect(img.bytes);
    const auto conflicts =
        report.findingsOf(CfbDefect::SectorOwnershipConflict);
    CHECK(!conflicts.empty());
    bool namesAlpha = false;
    bool namesBeta = false;
    bool reportsSharedSector = false;
    for (const cfb::CfbFinding* finding : conflicts) {
        if (finding->sector == alphaStart) {
            reportsSharedSector = true;
        }
        if (finding->path.find("alpha.bin") != std::string::npos ||
            finding->relatedPath.find("alpha.bin") != std::string::npos) {
            namesAlpha = true;
        }
        if (finding->path.find("beta.bin") != std::string::npos ||
            finding->relatedPath.find("beta.bin") != std::string::npos) {
            namesBeta = true;
        }
    }
    CHECK(reportsSharedSector);
    CHECK(namesAlpha);
    CHECK(namesBeta);
    CHECK(conflicts.size() >= 8u);

    const cfb::CfbEntryInfo* alpha = report.entryByPath("/alpha.bin");
    const cfb::CfbEntryInfo* beta = report.entryByPath("/beta.bin");
    CHECK(alpha != nullptr && beta != nullptr);
    if (alpha && beta) {
        CHECK(beta->data == alpha->data);
        CHECK(beta->data == patternBytes(4096, 0xAA));
    }
}

void test_minifat_out_of_bounds() {
    Node root;
    root.children.push_back(
        Node::streamNode("small.txt", patternBytes(100, 0x66)));
    BuiltImage img = cfb_test::buildCfbImage(root, 3);
    int idx = img.indexOf("/small.txt");
    CHECK(idx >= 0);
    img.patchEntry32(idx, 0x74, 512);

    cfb::CfbReport report = cfb::CfbInspector::inspect(img.bytes);
    const auto oob = report.findingsOf(CfbDefect::MiniFatSectorOutOfRange);
    CHECK(!oob.empty());
    bool foundStart = false;
    for (const cfb::CfbFinding* f : oob) {
        if (f->sector == 512u && f->entryIndex == idx &&
            f->path.find("small.txt") != std::string::npos) {
            foundStart = true;
        }
    }
    CHECK(foundStart);
}

void test_minifat_boundary_overflow() {
    Node root;
    root.children.push_back(
        Node::streamNode("escape.txt", patternBytes(128, 0x77)));
    BuiltImage img = cfb_test::buildCfbImage(root, 3);
    int idx = img.indexOf("/escape.txt");
    uint32_t miniStart = img.startOf("/escape.txt");
    CHECK(idx >= 0);
    CHECK_EQ(miniStart, 0u);
    size_t miniFatOff = img.sectorOffset(img.miniFatSector);
    img.write32(miniFatOff + miniStart * 4u, 100);
    img.write32(miniFatOff + 100u * 4u, cfb_test::kEndOfChain);

    cfb::CfbReport report = cfb::CfbInspector::inspect(img.bytes);
    const auto overflow =
        report.findingsOf(CfbDefect::MiniStreamBoundaryOverflow);
    CHECK(!overflow.empty());
    if (!overflow.empty()) {
        CHECK_EQ(overflow.front()->sector, 100u);
        CHECK_EQ(overflow.front()->entryIndex, idx);
        CHECK(overflow.front()->path.find("escape.txt") !=
              std::string::npos);
    }
}

void test_tree_cycle_and_bad_pointer() {
    Node store = Node::storageNode(
        "Store", {Node::streamNode("a.txt", patternBytes(10, 1)),
                  Node::streamNode("b.txt", patternBytes(10, 2))});
    Node root;
    root.children.push_back(store);
    BuiltImage img = cfb_test::buildCfbImage(root, 3);
    int bIdx = img.indexOf("/Store/b.txt");
    CHECK(bIdx >= 0);
    img.patchEntry32(bIdx, 0x44, static_cast<uint32_t>(bIdx));

    cfb::CfbReport report = cfb::CfbInspector::inspect(img.bytes);
    const auto cycles = report.findingsOf(CfbDefect::TreeCycle);
    CHECK(!cycles.empty());
    if (!cycles.empty()) {
        CHECK_EQ(cycles.front()->entryIndex, bIdx);
    }

    Node root2;
    root2.children.push_back(
        Node::streamNode("one.txt", patternBytes(8, 3)));
    root2.children.push_back(
        Node::streamNode("two.txt", patternBytes(8, 4)));
    BuiltImage img2 = cfb_test::buildCfbImage(root2, 3);
    int oneIdx = img2.indexOf("/one.txt");
    CHECK(oneIdx >= 0);
    img2.patchEntry32(oneIdx, 0x48, 7777);
    cfb::CfbReport report2 = cfb::CfbInspector::inspect(img2.bytes);
    const auto oob = report2.findingsOf(CfbDefect::TreePointerOutOfRange);
    CHECK(!oob.empty());
    if (!oob.empty()) {
        CHECK_EQ(oob.front()->entryIndex, oneIdx);
        CHECK_EQ(oob.front()->value, 7777u);
    }
}

void test_duplicate_sibling_names() {
    Node root;
    root.children.push_back(
        Node::streamNode("Dup.txt", patternBytes(32, 1)));
    root.children.push_back(
        Node::streamNode("dup.txt", patternBytes(32, 2)));
    BuiltImage img = cfb_test::buildCfbImage(root, 3);
    cfb::CfbReport report = cfb::CfbInspector::inspect(img.bytes);
    const auto dups = report.findingsOf(CfbDefect::TreeDuplicateName);
    CHECK(!dups.empty());
    if (!dups.empty()) {
        CHECK(dups.front()->path.find("dup.txt") != std::string::npos);
        CHECK(dups.front()->relatedPath.find("Dup.txt") !=
              std::string::npos);
    }
}

void test_orphan_hidden_stream() {
    Node root;
    root.children.push_back(
        Node::streamNode("Visible.txt",
                         std::vector<uint8_t>{'v', 'i', 's', 'i', 'b', 'l', 'e'}));
    root.children.push_back(Node::hiddenStreamNode(
        "HiddenMacro",
        std::vector<uint8_t>{'M', 'A', 'L', 'I', 'C', 'I', 'O', 'U', 'S'}));
    BuiltImage img = cfb_test::buildCfbImage(root, 3);
    int hiddenIdx = img.indexOf("/HiddenMacro");
    CHECK(hiddenIdx >= 0);
    cfb::CfbReport report = cfb::CfbInspector::inspect(img.bytes);
    const auto orphans = report.findingsOf(CfbDefect::OrphanDirectoryEntry);
    CHECK(!orphans.empty());
    bool hiddenReported = false;
    for (const cfb::CfbFinding* f : orphans) {
        if (f->entryIndex == hiddenIdx &&
            f->path.find("HiddenMacro") != std::string::npos) {
            hiddenReported = true;
        }
    }
    CHECK(hiddenReported);
    const cfb::CfbEntryInfo* hidden = report.entryByPath("/HiddenMacro");
    CHECK(hidden != nullptr);
    if (hidden) {
        CHECK(!hidden->reachable);
        CHECK(hidden->dataComplete);
        const std::vector<uint8_t> hiddenPayload = {
            'M', 'A', 'L', 'I', 'C', 'I', 'O', 'U', 'S'};
        CHECK(hidden->data == hiddenPayload);
    }
    const cfb::CfbEntryInfo* visible = report.entryByPath("/Visible.txt");
    CHECK(visible != nullptr && visible->reachable);
}

void test_directory_name_and_root_rules() {
    BuiltImage img = cfb_test::buildCfbImage(standardRoot(), 3);
    int idx = img.indexOf("/hello.txt");
    CHECK(idx >= 0);
    img.rewriteEntryName(idx, "Bad/Name!.doc");
    cfb::CfbReport report = cfb::CfbInspector::inspect(img.bytes);
    CHECK(report.countDefect(CfbDefect::DirectoryNameIllegalChar) >= 2u);

    BuiltImage lenImg = cfb_test::buildCfbImage(standardRoot(), 3);
    int lenIdx = lenImg.indexOf("/hello.txt");
    lenImg.patchEntry16(lenIdx, 0x40, 66);
    cfb::CfbReport lenReport = cfb::CfbInspector::inspect(lenImg.bytes);
    CHECK(lenReport.hasDefect(CfbDefect::DirectoryNameLengthInvalid));

    BuiltImage nulImg = cfb_test::buildCfbImage(standardRoot(), 3);
    int nulIdx = nulImg.indexOf("/hello.txt");
    nulImg.rewriteEntryName(nulIdx, "NotTerminated");
    nulImg.patchEntry16(nulIdx, 0x40, 20);
    nulImg.write16(nulImg.entryOffset(nulIdx) + 18, 0x0041);
    cfb::CfbReport nulReport = cfb::CfbInspector::inspect(nulImg.bytes);
    CHECK(nulReport.hasDefect(CfbDefect::DirectoryNameNotTerminated));

    BuiltImage rootImg = cfb_test::buildCfbImage(standardRoot(), 3);
    rootImg.patchEntry8(0, 0x42, 2);
    cfb::CfbReport rootReport = cfb::CfbInspector::inspect(rootImg.bytes);
    CHECK(rootReport.hasDefect(CfbDefect::RootEntryInvalid));
}

void test_v3_stream_size_high32() {
    Node root;
    root.children.push_back(
        Node::streamNode("wide.txt", patternBytes(100, 0x88)));
    BuiltImage img = cfb_test::buildCfbImage(root, 3);
    int idx = img.indexOf("/wide.txt");
    CHECK(idx >= 0);
    img.patchEntry32(idx, 0x7C, 1);

    cfb::CfbReport report = cfb::CfbInspector::inspect(img.bytes);
    const auto high =
        report.findingsOf(CfbDefect::StreamSizeHigh32NonZeroV3);
    CHECK(!high.empty());
    if (!high.empty()) {
        CHECK_EQ(high.front()->entryIndex, idx);
        CHECK_EQ(high.front()->value, UINT64_C(0x100000000) + 100u);
    }
}

void test_v4_adversarial_chain_and_overlap() {
    Node cleanRoot;
    cleanRoot.children.push_back(
        Node::streamNode("v4big.bin", patternBytes(8192, 0x99)));
    cleanRoot.children.push_back(
        Node::streamNode("v4small.txt", patternBytes(128, 0xAB)));
    BuiltImage cleanImg = cfb_test::buildCfbImage(cleanRoot, 4);
    cfb::CfbReport cleanReport = cfb::CfbInspector::inspect(cleanImg.bytes);
    if (!cleanReport.clean()) {
        std::printf("%s\n", cleanReport.formatText().c_str());
    }
    CHECK(cleanReport.clean());
    const cfb::CfbEntryInfo* cleanBig = cleanReport.entryByPath("/v4big.bin");
    CHECK(cleanBig != nullptr && cleanBig->dataComplete);

    Node root;
    root.children.push_back(
        Node::streamNode("v4big.bin", patternBytes(8192, 0x99)));
    root.children.push_back(Node::hiddenStreamNode(
        "v4hidden", patternBytes(64, 0xAA)));
    BuiltImage img = cfb_test::buildCfbImage(root, 4);

    uint32_t start = img.startOf("/v4big.bin");
    img.setFatEntry(start, start);
    cfb::CfbReport loopReport = cfb::CfbInspector::inspect(img.bytes);
    CHECK(loopReport.hasDefect(CfbDefect::FatChainSelfReference) ||
          loopReport.hasDefect(CfbDefect::FatChainCycle));

    BuiltImage orphanImg = cfb_test::buildCfbImage(root, 4);
    cfb::CfbReport orphanReport = cfb::CfbInspector::inspect(orphanImg.bytes);
    CHECK(orphanReport.hasDefect(CfbDefect::OrphanDirectoryEntry));
}

void test_report_api_surface() {
    BuiltImage img = cfb_test::buildCfbImage(standardRoot(), 3);
    cfb::CfbReport report = cfb::CfbInspector::inspect(img.bytes);
    CHECK_EQ(report.errorCount(), 0u);
    CHECK(!report.hasErrors());
    CHECK(cfb::CfbInspector::defectCode(CfbDefect::FatChainCycle) != nullptr);
    CHECK(std::string(cfb::CfbInspector::defectName(
                          CfbDefect::SectorOwnershipConflict)) ==
          "SectorOwnershipConflict");
    std::string text = report.formatText();
    CHECK(text.find("CFB Structural Inspection Report") != std::string::npos);
    CHECK(text.find("STRUCTURALLY CLEAN") != std::string::npos);

    cfb::CfbReport fileReport =
        cfb::CfbInspector::inspectFile("/nonexistent/cfb/does-not-exist.cfb");
    CHECK(fileReport.hasDefect(CfbDefect::InputUnreadable));
}

} // namespace

int main() {
    std::printf("CFB Inspector self-contained unit tests\n");
    RUN_TEST(test_valid_v3);
    RUN_TEST(test_valid_v4);
    RUN_TEST(test_header_attacks);
    RUN_TEST(test_version_shift_mixing);
    RUN_TEST(test_fat_chain_loop);
    RUN_TEST(test_fat_chain_too_short);
    RUN_TEST(test_difat_out_of_bounds_and_reserved);
    RUN_TEST(test_difat_chain_cycle);
    RUN_TEST(test_shared_physical_sector_dual_view);
    RUN_TEST(test_minifat_out_of_bounds);
    RUN_TEST(test_minifat_boundary_overflow);
    RUN_TEST(test_tree_cycle_and_bad_pointer);
    RUN_TEST(test_duplicate_sibling_names);
    RUN_TEST(test_orphan_hidden_stream);
    RUN_TEST(test_directory_name_and_root_rules);
    RUN_TEST(test_v3_stream_size_high32);
    RUN_TEST(test_v4_adversarial_chain_and_overlap);
    RUN_TEST(test_report_api_surface);

    std::printf("\n==================================================\n");
    std::printf("checks=%d failures=%d\n", g_checks, g_failures);
    if (g_failures == 0) {
        std::printf("ALL TESTS PASSED\n");
    } else {
        std::printf("TESTS FAILED\n");
    }
    return g_failures == 0 ? 0 : 1;
}
