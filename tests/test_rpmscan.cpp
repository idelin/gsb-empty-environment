// Self-contained unit tests for rpmscan.  No third-party framework: a small
// CHECK macro harness with a process exit code.
//
// The fixture catalogue in rpm_builder.hpp covers the compliant minimal RPM
// and every attack class named in the task.  Additional tests cover the
// SHA-256 known-answer vectors, API robustness on malformed/random input and
// file-based scanning.

#include "rpm_builder.hpp"

#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void reportFailure(const char* file, int line, const std::string& expression) {
    ++g_failures;
    std::printf("  FAIL %s:%d  CHECK(%s)\n", file, line, expression.c_str());
}

#define CHECK(condition)                                                      \
    do {                                                                      \
        ++g_checks;                                                           \
        if (!(condition)) {                                                   \
            reportFailure(__FILE__, __LINE__, #condition);                    \
        }                                                                     \
    } while (false)

template <typename Actual, typename Expected>
void checkEqualAt(const char* file, int line, const char* actualExpression,
                  const char* expectedExpression, const Actual& actual,
                  const Expected& expected) {
    ++g_checks;
    if (!(actual == expected)) {
        ++g_failures;
        std::printf("  FAIL %s:%d  CHECK_EQ(%s, %s)\n", file, line,
                    actualExpression, expectedExpression);
    }
}

#define CHECK_EQ(actual, expected)                                            \
    checkEqualAt(__FILE__, __LINE__, #actual, #expected, (actual), (expected))

bool resultHasCodeName(const rpmscan::ScanResult& result,
                       const std::string& codeName) {
    for (const rpmscan::Finding& finding : result.findings) {
        if (codeName == rpmscan::codeName(finding.code)) {
            return true;
        }
    }
    return false;
}

void testSha256Vectors() {
    std::printf("[test] SHA-256 known-answer vectors\n");
    CHECK_EQ(rpmscan::sha256Hex(nullptr, 0),
             std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    const std::string abc = "abc";
    CHECK_EQ(rpmscan::sha256Hex(reinterpret_cast<const std::uint8_t*>(abc.data()),
                                abc.size()),
             std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    // Multi-block / padding-boundary vector independently verified against
    // Node's crypto.createHash("sha256").
    const std::string thousandAs(1000, 'a');
    CHECK_EQ(rpmscan::sha256Hex(
                 reinterpret_cast<const std::uint8_t*>(thousandAs.data()),
                 thousandAs.size()),
             std::string("41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3"));
    const std::string boundary56(56, 'a');
    CHECK_EQ(rpmscan::sha256Hex(
                 reinterpret_cast<const std::uint8_t*>(boundary56.data()),
                 boundary56.size()),
             std::string("b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a"));
}

void testBenignSample() {
    std::printf("[test] compliant minimal RPM passes with zero findings\n");
    const std::vector<std::uint8_t> image = rpmtest::makeFixture(
        rpmtest::FixtureKind::Benign);
    const rpmscan::ScanResult result = rpmscan::scanRpm(image);

    if (!result.accepted) {
        std::printf("  unexpected findings on benign sample:\n");
        for (const rpmscan::Finding& f : result.findings) {
            std::printf("    - %s: %s\n", rpmscan::codeName(f.code),
                        f.message.c_str());
        }
    }
    CHECK(result.accepted);
    CHECK_EQ(result.findings.size(), 0u);
    CHECK(result.sha256Verified);
    CHECK_EQ(result.headers.size(), 2u);
    CHECK_EQ(result.headers[0].role, std::string("signature"));
    CHECK_EQ(result.headers[1].role, std::string("main"));
    CHECK_EQ(result.headers[0].nindex, 4u);  // region + sha256 + size + payload
    CHECK_EQ(result.headers[1].nindex, 9u);  // region + 8 metadata tags
    CHECK_EQ(result.payloadSize, 64u);
    CHECK_EQ(result.payloadOffset, result.mainHeaderEnd);
    CHECK_EQ(result.mainOffset % 8u, 0u);
    CHECK_EQ(result.fileSize, image.size());
    CHECK_EQ(result.sha256ExpectedHex.size(), 64u);
    CHECK_EQ(result.sha256ComputedHex, result.sha256ExpectedHex);

    const std::string recomputed = rpmscan::sha256Hex(
        image.data() + result.mainOffset,
        result.mainHeaderEnd - result.mainOffset);
    CHECK_EQ(recomputed, result.sha256ComputedHex);

    CHECK_EQ(result.files.size(), 1u);
    CHECK_EQ(result.files[0].path, std::string("/opt/demo/hello.txt"));
    CHECK_EQ(result.files[0].dirIndex, 0u);
    CHECK_EQ(result.files[0].size, 5u);
    CHECK_EQ(result.files[0].mode, static_cast<std::uint16_t>(0100644));
    CHECK_EQ(result.totalFileSize, 5u);
    CHECK(!result.fileSizeOverflow);

    const std::string json = rpmscan::toJson(result);
    CHECK(json.find("\"accepted\":true") != std::string::npos);
    CHECK(json.find("\"code\"") == std::string::npos);  // no findings
}

void testFixtureCatalog() {
    std::printf("[test] %zu attack fixtures are detected precisely\n",
                rpmtest::fixtureCatalog().size() - 1);
    for (const rpmtest::FixtureInfo& info : rpmtest::fixtureCatalog()) {
        if (info.kind == rpmtest::FixtureKind::Benign) {
            continue;
        }
        const std::vector<std::uint8_t> image = rpmtest::makeFixture(info.kind);
        const rpmscan::ScanResult result = rpmscan::scanRpm(image);

        bool codeFound = resultHasCodeName(result, info.expectedCode);
        if (!codeFound) {
            std::printf("  FAIL fixture %s: expected code %s; got:\n",
                        info.fileName, info.expectedCode);
            for (const rpmscan::Finding& f : result.findings) {
                std::printf("      %s @%llu %s\n",
                            rpmscan::codeName(f.code),
                            static_cast<unsigned long long>(f.fileOffset),
                            f.message.c_str());
            }
        }
        CHECK(codeFound);
        CHECK(!result.accepted);
        CHECK(result.rejectionCount() > 0);

        // The JSON rendering must carry the stable code for the CLI driver.
        const std::string json = rpmscan::toJson(result);
        const std::string needle = std::string("\"code\":\"") +
                                   info.expectedCode + "\"";
        CHECK(json.find(needle) != std::string::npos);
    }
}

void testRequiredHeadlineAttacks() {
    std::printf("[test] headline attack classes from the task statement\n");

    // Negative-offset immutable region smuggling.
    auto smuggled = rpmscan::scanRpm(
        rpmtest::makeFixture(rpmtest::FixtureKind::RegionSmuggle));
    CHECK(smuggled.has(rpmscan::Code::RegionRilMismatch));
    CHECK(smuggled.has(rpmscan::Code::DuplicateTag) == false);

    // Index data-region overlap.
    auto overlap = rpmscan::scanRpm(
        rpmtest::makeFixture(rpmtest::FixtureKind::IndexOverlap));
    CHECK(overlap.has(rpmscan::Code::DataRangeOverlap));
    // A Main Header without RPMTAG_HEADERIMMUTABLE is fail-closed rejected.
    CHECK(overlap.has(rpmscan::Code::RegionTagMissing));

    // Unaligned integers (all three widths).
    for (rpmtest::FixtureKind kind : {rpmtest::FixtureKind::MisalignedInt16,
                                      rpmtest::FixtureKind::MisalignedInt32,
                                      rpmtest::FixtureKind::MisalignedInt64}) {
        auto result = rpmscan::scanRpm(rpmtest::makeFixture(kind));
        CHECK(result.has(rpmscan::Code::MisalignedInteger));
    }

    // DIRINDEXES out of range.
    auto dirOob = rpmscan::scanRpm(
        rpmtest::makeFixture(rpmtest::FixtureKind::DirIndexOob));
    CHECK(dirOob.has(rpmscan::Code::DirIndexOutOfRange));

    // Path traversal.
    auto traversal = rpmscan::scanRpm(
        rpmtest::makeFixture(rpmtest::FixtureKind::PathTraversal));
    CHECK(traversal.has(rpmscan::Code::PathTraversal));
    const rpmscan::Finding* pathFinding =
        traversal.find(rpmscan::Code::PathTraversal);
    CHECK(pathFinding != nullptr);
    if (pathFinding != nullptr) {
        CHECK(pathFinding->message.find("..") != std::string::npos);
    }

    // SHA-256 tampering (tag and header).
    CHECK(rpmscan::scanRpm(rpmtest::makeFixture(
              rpmtest::FixtureKind::ShaTamperTag))
              .has(rpmscan::Code::Sha256Mismatch));
    CHECK(rpmscan::scanRpm(rpmtest::makeFixture(
              rpmtest::FixtureKind::ShaTamperHeader))
              .has(rpmscan::Code::Sha256Mismatch));
}

void testMalformedInputRobustness() {
    std::printf("[test] malformed / random inputs never crash\n");

    rpmscan::ScanResult nullResult = rpmscan::scanRpm(nullptr, 0);
    CHECK(!nullResult.accepted);
    CHECK(nullResult.has(rpmscan::Code::FileTooShort));

    const std::vector<std::uint8_t> empty;
    CHECK(!rpmscan::scanRpm(empty).accepted);

    const std::vector<std::uint8_t> tiny(10, 0xED);
    CHECK(!rpmscan::scanRpm(tiny).accepted);

    std::vector<std::uint8_t> zeros(512, 0);
    rpmscan::ScanResult zeroResult = rpmscan::scanRpm(zeros);
    CHECK(!zeroResult.accepted);

    // Deterministic pseudo-random bytes.
    std::vector<std::uint8_t> random(1024);
    std::uint32_t seed = 0x12345678u;
    for (std::uint8_t& byte : random) {
        seed = seed * 1664525u + 1013904223u;
        byte = static_cast<std::uint8_t>(seed >> 16);
    }
    rpmscan::ScanResult randomResult = rpmscan::scanRpm(random);
    CHECK(!randomResult.accepted);

    // Byte mutations of the benign image must be handled safely.
    const std::vector<std::uint8_t> benign =
        rpmtest::makeFixture(rpmtest::FixtureKind::Benign);
    const rpmscan::ScanResult benignBase = rpmscan::scanRpm(benign);
    CHECK(benignBase.accepted);

    // Any flip inside the raw Main Header stream invalidates the SHA-256
    // commitment (or corrupts framing), so every such mutation is rejected.
    for (std::size_t position = benignBase.mainOffset;
         position < benignBase.mainHeaderEnd; ++position) {
        std::vector<std::uint8_t> mutated = benign;
        mutated[position] ^= 0x01u;
        const rpmscan::ScanResult mutatedResult = rpmscan::scanRpm(mutated);
        CHECK(!mutatedResult.accepted);
        CHECK(mutatedResult.has(rpmscan::Code::Sha256Mismatch) ||
              mutatedResult.has(rpmscan::Code::HeaderTruncated) ||
              mutatedResult.has(rpmscan::Code::HeaderMagic));
    }

    // Arbitrary single-byte mutations across the whole image must never crash
    // or loop; payload-region flips may legitimately stay accepted because
    // the mandated digest covers only the Main Header byte stream.
    for (std::uint32_t iteration = 0; iteration < 256; ++iteration) {
        std::vector<std::uint8_t> mutated = benign;
        const std::size_t position = (iteration * 37u) % mutated.size();
        mutated[position] =
            static_cast<std::uint8_t>((iteration * 7u + 1u) & 0xffu);
        rpmscan::scanRpm(mutated);
    }

    // Flipping the Lead magic must always be reported.
    std::vector<std::uint8_t> badMagic = benign;
    badMagic[0] ^= 0xffu;
    CHECK(rpmscan::scanRpm(badMagic).has(rpmscan::Code::LeadMagic));
}

void testFileScan() {
#ifdef RPMTEST_FIXTURES_DIR
    const std::string benignPath =
        std::string(RPMTEST_FIXTURES_DIR) + "/benign.rpm";
    std::ifstream probe(benignPath, std::ios::binary);
    if (probe.is_open()) {
        probe.close();
        std::printf("[test] scanRpmFile(%s)\n", benignPath.c_str());
        const rpmscan::ScanResult result = rpmscan::scanRpmFile(benignPath);
        CHECK(result.accepted);
        CHECK_EQ(result.findings.size(), 0u);

        const rpmscan::ScanResult missing =
            rpmscan::scanRpmFile(std::string(RPMTEST_FIXTURES_DIR) +
                                 "/does-not-exist.rpm");
        CHECK(!missing.accepted);
        CHECK(missing.has(rpmscan::Code::FileReadError));
    } else {
        std::printf("[test] skip scanRpmFile (fixture absent: %s)\n",
                    benignPath.c_str());
    }
#else
    std::printf("[test] scanRpmFile skipped (RPMTEST_FIXTURES_DIR unset)\n");
#endif
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("rpmscan %s unit tests\n", rpmscan::version());
    testSha256Vectors();
    testBenignSample();
    testFixtureCatalog();
    testRequiredHeadlineAttacks();
    testMalformedInputRobustness();
    testFileScan();

    std::printf("\n================================================================\n");
    std::printf("checks=%d failures=%d\n", g_checks, g_failures);
    if (g_failures == 0) {
        std::printf("ALL TESTS PASSED\n");
        return 0;
    }
    std::printf("TESTS FAILED\n");
    return 1;
}
