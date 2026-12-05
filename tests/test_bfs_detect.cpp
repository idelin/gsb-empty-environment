// test_bfs_detect.cpp - Self-contained test suite for the BFS detector.
//
// No external test framework: a tiny assertion harness plus generated in-memory
// images. The valid micro-image must be reported clean (zero false positives);
// every malicious fixture must produce exactly the expected classification.
#include "bfsdetect/bfs_detect.hpp"
#include "bfs_image_builder.hpp"

#include <cstdio>
#include <string>

using namespace bfsdetect;
using namespace bfsfixture;

namespace {

int g_checks = 0;
int g_failures = 0;
int g_tests = 0;
int g_test_failures = 0;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        ++g_checks;                                                                  \
        if (!(cond)) {                                                               \
            ++g_failures;                                                            \
            std::printf("    CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                            \
    } while (0)

#define CHECK_EQ_INT(a, b)                                                           \
    do {                                                                             \
        ++g_checks;                                                                  \
        long long va_ = static_cast<long long>(a);                                    \
        long long vb_ = static_cast<long long>(b);                                   \
        if (va_ != vb_) {                                                            \
            ++g_failures;                                                            \
            std::printf("    CHECK_EQ failed %s:%d: %s = %lld vs %s = %lld\n",       \
                        __FILE__, __LINE__, #a, va_, #b, vb_);                      \
        }                                                                            \
    } while (0)

template <typename Fn>
void runTest(const char* name, Fn fn) {
    ++g_tests;
    const int before = g_failures;
    std::printf("[ RUN  ] %s\n", name);
    fn();
    if (g_failures == before) {
        std::printf("[ PASS ] %s\n", name);
    } else {
        ++g_test_failures;
        std::printf("[ FAIL ] %s (%d check failure(s) so far)\n", name,
                    g_failures - before);
    }
}

void dumpReport(const Report& r) {
    std::printf("    --- report ---\n%s    ----------------\n", r.text().c_str());
}

struct Case {
    const char* name;
    Image (*build)();
    Code expected;
    RunPath expectedPath = RunPath::Unknown;
    bool exactSingleFinding = true;
};

void testValidImageClean() {
    Image img = buildValid();
    CHECK_EQ_INT(img.size(), 128u * 1024u);
    Report r = scanImage(img);
    if (!r.clean()) dumpReport(r);
    CHECK(r.clean());
    CHECK_EQ_INT(r.findings.size(), 0u);
    CHECK(r.text().find("CLEAN") != std::string::npos);

    // Pointer/size overload must agree with the vector overload.
    Report r2 = scanImage(img.data(), img.size());
    CHECK(r2.clean());
}

void testEmptyInput() {
    Report r = scanImage(nullptr, 0);
    CHECK(!r.clean());
    CHECK(r.has(Code::InputTooShort));
    Report r3 = scanImage(static_cast<const std::uint8_t*>(nullptr), 10);
    CHECK(r3.has(Code::InputTooShort));
}

void testCodeNamesStable() {
    CHECK(std::string(codeName(Code::RunOverlap)) == "RUN_OVERLAP");
    CHECK(std::string(codeName(Code::BTreeCycle)) == "BTREE_CYCLE");
    CHECK(std::string(codeName(Code::AttrCycle)) == "ATTR_CYCLE");
    CHECK(std::string(codeName(Code::GeometryOverflow)) == "GEOMETRY_OVERFLOW");
    CHECK(std::string(runPathName(RunPath::DoubleData)) == "double_indirect_data");
}

void testMaliciousClassification() {
    const Case cases[] = {
        // The five required attack classes.
        {"superblock-64bit-overflow", makeSuperblockOverflow, Code::GeometryOverflow},
        {"double-indirect-run-overlap-intra-file", makeDoubleIndirectOverlap,
         Code::RunOverlap, RunPath::DoubleData},
        {"btree-pointer-cycle-cross-level", makeBTreeCycle, Code::BTreeCycle},
        {"btree-key-array-overflow", makeBTreeKeyOverflow, Code::BTreeKeyArrayOverflow},
        {"attribute-recursive-cycle", makeAttrCycle, Code::AttrCycle},
        // Additional invariant coverage and precision checks.
        {"superblock-exceeds-image-length", makeSuperblockExceedsImage,
         Code::GeometryOverflow},
        {"double-indirect-overlap-cross-file", makeDoubleIndirectCrossFile,
         Code::RunOverlap, RunPath::DoubleData},
        {"btree-self-loop", makeBTreeSelfLoop, Code::BTreeCycle},
        {"btree-unaligned-node-pointer", makeBTreeUnaligned, Code::BTreeNodeUnaligned},
        {"btree-depth-exceeded", makeBTreeDepthExceeded, Code::BTreeDepthExceeded},
        {"attribute-self-reference", makeAttrSelfLoop, Code::AttrCycle},
        {"small-data-wrap-overflow", makeSmallDataOverflow, Code::SmallDataOverflow},
        {"active-run-length-zero", makeRunLengthZero, Code::RunLengthZero},
        {"run-invades-superblock", makeRunInvadesMetadata, Code::RunInvadesMetadata},
        {"stream-size-exceeds-mapping", makeStreamSizeTooLarge, Code::StreamSizeTooLarge},
        {"superblock-magic-corruption", makeSuperblockMagic, Code::SuperblockMagic},
        {"invalid-block-size", makeInvalidBlockSize, Code::InvalidBlockSize},
    };

    for (const Case& tc : cases) {
        Image img = tc.build();
        Report r = scanImage(img);
        const bool hasExpected = r.has(tc.expected);
        if (!hasExpected) {
            std::printf("    case '%s': expected %s but not found\n", tc.name,
                        codeName(tc.expected));
            dumpReport(r);
        }
        CHECK(hasExpected);
        CHECK_EQ_INT(r.count(tc.expected), 1u);
        if (tc.exactSingleFinding) {
            if (r.findings.size() != 1) {
                std::printf("    case '%s': expected exactly 1 finding, got %zu\n",
                            tc.name, r.findings.size());
                dumpReport(r);
            }
            CHECK_EQ_INT(r.findings.size(), 1u);
        }
        if (tc.expectedPath != RunPath::Unknown && hasExpected) {
            bool pathMatches = false;
            for (const Finding& f : r.findings) {
                if (f.code == tc.expected &&
                    (f.path == tc.expectedPath || f.pathOther == tc.expectedPath)) {
                    pathMatches = true;
                }
            }
            if (!pathMatches) {
                std::printf("    case '%s': no %s finding with path %s\n", tc.name,
                            codeName(tc.expected), runPathName(tc.expectedPath));
                for (const Finding& f : r.findings) {
                    std::printf("      finding %s path=%s\n", f.codeName.c_str(),
                                runPathName(f.path));
                    if (f.pathOther != RunPath::Unknown) {
                        std::printf("        counterpart inode=%u path=%s\n",
                                    f.inodeOther, runPathName(f.pathOther));
                    }
                }
            }
            CHECK(pathMatches);
        }
    }
}

// The valid image must remain clean when extra benign structure is exercised
// through repeated scans (determinism / no state leakage).
void testRepeatedScansDeterministic() {
    Image img = buildValid();
    for (int i = 0; i < 5; ++i) {
        Report r = scanImage(img);
        CHECK(r.clean());
    }
}

} // namespace

int main() {
    std::printf("BFS static detector test suite (C++17, no external deps)\n");
    runTest("valid micro BFS image -> zero findings", testValidImageClean);
    runTest("empty/short input classification", testEmptyInput);
    runTest("stable code/path names", testCodeNamesStable);
    runTest("malicious images -> precise classification", testMaliciousClassification);
    runTest("repeated scans deterministic", testRepeatedScansDeterministic);

    std::printf("\n==== %d checks, %d failures across %d tests (%d failed tests) ====\n",
                g_checks, g_failures, g_tests, g_test_failures);
    return (g_failures == 0 && g_test_failures == 0) ? 0 : 1;
}
