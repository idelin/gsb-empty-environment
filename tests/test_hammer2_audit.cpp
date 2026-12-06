#include "hammer2_audit/hammer2_audit.hpp"
#include "image_builder.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace h2audit;
using namespace h2test;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "CHECK FAILED: " << file << ':' << line << ' '
                  << expression << '\n';
    }
}

#define CHECK(condition) check((condition), #condition, __FILE__, __LINE__)

void expectCode(const AuditResult& result, Code code) {
    const bool found = result.hasCode(code);
    check(found, ("expected code " + std::string(codeName(code))).c_str(),
          __FILE__, __LINE__);
    if (!found) {
        std::cerr << result.report();
    }
}

std::size_t countCode(const AuditResult& result, Code code) {
    std::size_t count = 0;
    for (const Finding& finding : result.findings) {
        if (finding.code == code) {
            ++count;
        }
    }
    return count;
}

void testCrc32KnownVector() {
    const std::uint8_t input[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    CHECK(crc32Ieee(input, sizeof(input)) == 0xCBF43926U);
}

void testValidMinimalImageIsClean() {
    ValidLayout layout = buildValidImage();
    const AuditResult result = auditVector(layout.image);

    if (!result.clean) {
        std::cerr << result.report();
    }
    CHECK(result.clean);
    CHECK(result.findings.empty());
    CHECK(result.stats.valid_volume_headers == 4U);
    CHECK(result.stats.active_volume_slot == 3U);
    CHECK(result.stats.mirror_tid == 1003U);
    CHECK(result.stats.volume_size == layout.image.size());
    CHECK(result.stats.freemap_leaves == 1U);
    CHECK(result.stats.blockrefs_visited == 5U);
    CHECK(auditBytes(layout.image.data(), layout.image.size()).clean);
}

void testInvalidRadixSamples() {
    const ValidLayout baseline = buildValidImage();
    for (const std::uint8_t radix : {5U, 17U}) {
        std::vector<std::uint8_t> image = baseline.image;
        const std::uint64_t data_off =
            (baseline.sroot_indirect & ~std::uint64_t(0x3FULL)) | radix;
        patchAllRootU64(image, RootSet::Sroot, 0,
                        kBlockRefDataOffOffset, data_off);

        const AuditResult result = auditVector(image);
        expectCode(result, Code::InvalidRadix);
        CHECK(!result.clean);
    }
}

void testPhysicalOffsetBoundsAndAlignment() {
    const ValidLayout baseline = buildValidImage();

    {
        std::vector<std::uint8_t> image = baseline.image;
        patchAllRootU64(image, RootSet::Sroot, 0,
                        kBlockRefDataOffOffset, 0x100000ULL | 10ULL);
        const AuditResult result = auditVector(image);
        expectCode(result, Code::BlockOutsideVolume);
        expectCode(result, Code::BlockOutsideFile);
        CHECK(!result.clean);
    }

    {
        std::vector<std::uint8_t> image = baseline.image;
        const std::uint64_t unaligned_offset = baseline.sroot_indirect + 0x40ULL;
        const std::uint64_t data_off =
            (unaligned_offset & ~std::uint64_t(0x3FULL)) | 10ULL;
        patchAllRootU64(image, RootSet::Sroot, 0,
                        kBlockRefDataOffOffset, data_off);
        const AuditResult result = auditVector(image);
        expectCode(result, Code::PhysicalOffsetUnaligned);
        CHECK(!result.clean);
    }
}

void testPhysicalIntervalOverlap() {
    const ValidLayout baseline = buildValidImage();
    std::vector<std::uint8_t> image = baseline.image;

    const RefSpec overlapping_data = RefSpec::block(
        BlockType::Data, baseline.inode + 0x100ULL, 8, 0x3000ULL, 8, 200);
    writeRef(image, baseline.sroot_indirect + kBlockRefSize, overlapping_data);

    const AuditResult result = auditVector(image);
    expectCode(result, Code::PhysicalIntervalOverlap);
    CHECK(!result.clean);
}

void testRadixParentChildCycle() {
    const ValidLayout baseline = buildValidImage();
    std::vector<std::uint8_t> image = baseline.image;

    putU8(image, baseline.inode + kBlockRefTypeOffset,
          static_cast<std::uint8_t>(BlockType::Indirect));
    putU64(image, baseline.inode + kBlockRefDataOffOffset,
           baseline.sroot_indirect | 10ULL);

    const AuditResult result = auditVector(image);
    expectCode(result, Code::RadixCycle);
    CHECK(!result.clean);
}

void testSharedNodeDagBomb() {
    std::vector<std::uint8_t> image = buildDagBombImage();
    const AuditResult result = auditVector(image);
    if (!result.hasCode(Code::SharedNodeDagBomb)) {
        std::cerr << result.report();
    }
    expectCode(result, Code::SharedNodeDagBomb);
    CHECK(!result.clean);
}

void testKeyHierarchyViolations() {
    const ValidLayout baseline = buildValidImage();

    {
        std::vector<std::uint8_t> image = baseline.image;
        putU64(image, baseline.sroot_indirect + kBlockRefKeyOffset, 0);
        putU64(image, baseline.sroot_indirect + kBlockRefKeyBitsOffset, 24);
        const AuditResult result = auditVector(image);
        expectCode(result, Code::KeyBitsNotDecreasing);
        CHECK(!result.clean);
    }

    {
        std::vector<std::uint8_t> image = baseline.image;
        putU64(image, baseline.sroot_indirect + kBlockRefKeyOffset,
               0x1000000ULL);
        const AuditResult result = auditVector(image);
        expectCode(result, Code::KeyIntervalOutOfParent);
        CHECK(!result.clean);
    }

    {
        std::vector<std::uint8_t> image = baseline.image;
        const RefSpec sibling = RefSpec::block(
            BlockType::Data, 0x60000ULL, 8, 0x18000ULL, 16, 300);
        writeRef(image, baseline.sroot_indirect + kBlockRefSize, sibling);
        const AuditResult result = auditVector(image);
        expectCode(result, Code::SiblingKeyOverlap);
        CHECK(!result.clean);
    }
}

void testFreemapFreeSpaceAliasing() {
    const ValidLayout baseline = buildValidImage();

    {
        std::vector<std::uint8_t> image = baseline.image;
        image[baseline.freemap_leaf] = 0x00;
        const AuditResult result = auditVector(image);
        expectCode(result, Code::FreemapUnallocatedAlias);
        CHECK(!result.clean);
    }

    {
        std::vector<std::uint8_t> image = baseline.image;
        putU64(image, baseline.freemap_node + kBlockRefKeyOffset, 100);
        const AuditResult result = auditVector(image);
        expectCode(result, Code::FreemapLeafMissing);
        CHECK(!result.clean);
    }
}

void testCorruptedAndConflictingVolumeHeaders() {
    const ValidLayout baseline = buildValidImage();

    {
        std::vector<std::uint8_t> image = baseline.image;
        for (std::uint32_t slot = 0; slot < kMaxVolumeSlots; ++slot) {
            image[static_cast<std::size_t>(slot) * kVolumeHeaderSize +
                  kSrootBlockSetOffset] ^= 0xFFU;
        }
        const AuditResult result = auditVector(image);
        expectCode(result, Code::NoValidVolumeHeader);
        CHECK(countCode(result, Code::VolumeHeaderCrcInvalid) == 4U);
        CHECK(!result.clean);
    }

    {
        std::vector<std::uint8_t> image = baseline.image;
        for (std::uint32_t slot = 0; slot < kMaxVolumeSlots; ++slot) {
            putU64(image,
                   static_cast<std::size_t>(slot) * kVolumeHeaderSize, 0);
        }
        const AuditResult result = auditVector(image);
        expectCode(result, Code::NoValidVolumeHeader);
        CHECK(!result.clean);
    }

    {
        std::vector<std::uint8_t> image = baseline.image;
        for (std::uint32_t slot = 0; slot < kMaxVolumeSlots; ++slot) {
            putU64(image,
                   static_cast<std::size_t>(slot) * kVolumeHeaderSize +
                       kVolumeHeaderVolumeSizeOffset,
                   static_cast<std::uint64_t>(image.size()) + 4096U);
        }
        resealAllHeaders(image);
        const AuditResult result = auditVector(image);
        expectCode(result, Code::VolumeSizeConflict);
        CHECK(result.findings.size() == 1U);
        CHECK(!result.clean);
    }

    {
        const AuditResult result = auditBytes(nullptr, 0);
        expectCode(result, Code::ImageEmpty);
        CHECK(!result.clean);
    }
}

}  // namespace

int main() {
    testCrc32KnownVector();
    testValidMinimalImageIsClean();
    testInvalidRadixSamples();
    testPhysicalOffsetBoundsAndAlignment();
    testPhysicalIntervalOverlap();
    testRadixParentChildCycle();
    testSharedNodeDagBomb();
    testKeyHierarchyViolations();
    testFreemapFreeSpaceAliasing();
    testCorruptedAndConflictingVolumeHeaders();

    std::cout << "HAMMER2 audit tests: " << g_checks << " checks, "
              << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
