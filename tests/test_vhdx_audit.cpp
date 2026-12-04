#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>

#include "vhdx_audit/audit.hpp"
#include "vhdx_audit/crc32c.hpp"
#include "vhdx_audit/guid.hpp"
#include "vhdx_builder.hpp"

using namespace vhdx_audit;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                       \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(condition)) {                                                    \
            ++g_failures;                                                      \
            std::cerr << "CHECK FAILED at " << __FILE__ << ":" << __LINE__     \
                      << ": " #condition << '\n';                               \
        }                                                                      \
    } while (0)

AuditReport auditImage(const std::vector<std::uint8_t>& image,
                       const AuditOptions& options = {}) {
    return auditBytes(image, options);
}

void printReportOnFailure(const AuditReport& report) {
    if (!report.accepted()) {
        std::cerr << report.summary();
    }
}

void test_crc32c_known_vectors() {
    const std::uint8_t message[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    CHECK(crc32c(message, sizeof(message)) == 0xE3069283u);
    CHECK(crc32c(nullptr, 0) == 0u);
    const std::uint8_t abc[] = {'a', 'b', 'c'};
    CHECK(crc32c(abc, 3) == 0x364B3FB7u);
}

void test_guid_binary_encoding() {
    // GUIDs on disk use Windows layout: Data1/Data2/Data3 little-endian,
    // Data4 raw in canonical order.
    const std::uint8_t batExpected[16] = {
        0x66, 0x77, 0xC2, 0x2D, 0x23, 0xF6, 0x00, 0x42,
        0x9D, 0x64, 0x11, 0x5E, 0x9B, 0xFD, 0x4A, 0x08};
    CHECK(std::memcmp(guidBatRegion().bytes.data(), batExpected, 16) == 0);
    CHECK(guidBatRegion().toString() == "2DC27766-F623-4200-9D64-115E9BFD4A08");

    const std::uint8_t metaExpected[16] = {
        0x06, 0xA2, 0x7C, 0x8B, 0x90, 0x47, 0x9A, 0x4B,
        0xB8, 0xFE, 0x57, 0x5F, 0x05, 0x0F, 0x88, 0x6E};
    CHECK(std::memcmp(guidMetadataRegion().bytes.data(), metaExpected, 16) == 0);
    CHECK(guidMetadataRegion().toString() ==
          "8B7CA206-4790-4B9A-B8FE-575F050F886E");

    CHECK(Guid::parse("not-a-guid").isZero());
    CHECK(Guid::parse("00000000-0000-0000-0000-000000000000").isZero());
}

void test_compliant_dynamic_vhdx() {
    const std::vector<std::uint8_t> image = vhdx_test::buildCompliantImage();
    const AuditReport report = auditImage(image);
    if (!report.accepted()) printReportOnFailure(report);

    CHECK(report.accepted());
    CHECK(report.findings.empty());
    CHECK(report.fileMagicOk);
    CHECK(report.fileSize == 8ULL * vhdx_audit::kMiB);

    CHECK(report.headers.size() == 2);
    CHECK(report.headers[0].magicOk && report.headers[0].checksumOk);
    CHECK(report.headers[1].magicOk && report.headers[1].checksumOk);
    CHECK(report.activeHeader == 0);

    CHECK(report.regionTables.size() == 2);
    CHECK(report.regionTables[0].magicOk && report.regionTables[0].checksumOk);
    CHECK(report.regionTables[1].magicOk && report.regionTables[1].checksumOk);
    CHECK(report.activeRegionTable == 0);
    CHECK(report.regions.size() == 2);
    CHECK(report.regions[0].guid == guidMetadataRegion());
    CHECK(report.regions[1].guid == guidBatRegion());

    CHECK(report.metadata.tableMagicOk);
    CHECK(report.metadata.entryCount == 5);
    CHECK(report.metadata.hasFileParameters);
    CHECK(report.metadata.blockSize == static_cast<std::uint32_t>(vhdx_audit::kMiB));
    CHECK(report.metadata.fileParametersFlags == 0);
    CHECK(!report.metadata.hasParent);
    CHECK(report.metadata.hasVirtualDiskSize);
    CHECK(report.metadata.virtualDiskSize == 4ULL * vhdx_audit::kMiB);
    CHECK(report.metadata.logicalSectorSize == 512);
    CHECK(report.metadata.physicalSectorSize == 4096);

    // ChunkRatio = (2^23 * 512) / 1 MiB = 4096; group stride = 4097.
    CHECK(report.bat.chunkRatio == 4096);
    CHECK(report.bat.stride == 4097);
    CHECK(report.bat.entryCount == vhdx_audit::kMiB / 8);
    CHECK(report.bat.mappedEntries.size() == 2);
    CHECK(report.bat.duplicateOffsetGroups == 0);
    CHECK(report.bat.overlapPairs == 0);
    CHECK(!report.hasCode(Code::HeaderSequenceFork));
    CHECK(!report.hasCode(Code::BatAliasDuplicateOffset));
}

void test_audit_file_round_trip_and_missing_file() {
    const std::string path = "vhdx_audit_compliant_fixture.vhdx";
    const std::vector<std::uint8_t> image = vhdx_test::buildCompliantImage();
    CHECK(vhdx_test::writeImageFile(image, path));

    const AuditReport report = auditFile(path);
    if (!report.accepted()) std::cerr << report.summary();
    CHECK(report.accepted());
    CHECK(report.hasCode(Code::FileReadError) == false);
    CHECK(std::remove(path.c_str()) == 0);

    const AuditReport missing = auditFile("vhdx_audit_does_not_exist_12345.vhdx");
    CHECK(missing.hasCode(Code::FileReadError));
    CHECK(!missing.accepted());
}

void test_dual_header_sequence_fork() {
    std::vector<std::uint8_t> image = vhdx_test::buildCompliantImage();

    // Both copies keep SequenceNumber == 1 and both carry valid CRC-32C, but
    // the second view diverges in its LogOffset field -> same-seq fork.
    vhdx_test::putU64(image, vhdx_test::kHeader2Offset + 0x48, 0x200000ULL);
    vhdx_test::recomputeHeaderCrc(image, vhdx_test::kHeader2Offset);

    const AuditReport report = auditImage(image);
    CHECK(report.hasCode(Code::HeaderSequenceFork));
    CHECK(report.headers[0].checksumOk && report.headers[1].checksumOk);
    CHECK(report.activeHeader == 0);  // deterministic tie picks copy 0
    CHECK(!report.accepted());
}

void test_header_checksum_corruption_fallback() {
    std::vector<std::uint8_t> image = vhdx_test::buildCompliantImage();
    image[vhdx_test::kHeader2Offset + 0x30] ^= 0xFFu;  // corrupt LogGuid byte

    const AuditReport report = auditImage(image);
    CHECK(report.hasCode(Code::HeaderChecksumMismatch));
    CHECK(!report.headers[1].checksumOk);
    CHECK(report.headers[0].checksumOk);
    CHECK(report.activeHeader == 0);
    // The valid first header and intact region/metadata/BAT still audit.
    CHECK(report.metadata.hasFileParameters);
    CHECK(report.metadata.blockSize == static_cast<std::uint32_t>(vhdx_audit::kMiB));
    CHECK(!report.hasCode(Code::RegionTableChecksumMismatch));
    CHECK(!report.accepted());  // fail-closed admission
}

void test_nonzero_log_guid_with_illegal_log_region() {
    vhdx_test::BuilderConfig config;
    config.logGuid = Guid::parse("aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa");
    config.logOffset = 0x12345ULL;  // not 1 MiB aligned and inside header area
    config.logLength = static_cast<std::uint32_t>(vhdx_audit::kMiB);
    std::vector<std::uint8_t> image = vhdx_test::buildCompliantImage(config);

    AuditReport report = auditImage(image);
    CHECK(report.hasCode(Code::HeaderLogAlignmentInvalid));
    CHECK(report.hasCode(Code::HeaderLogInvadesHeaderArea));
    CHECK(!report.hasCode(Code::HeaderSequenceFork));  // copies identical
    CHECK(!report.accepted());

    // Out-of-bounds log extent variant.
    vhdx_test::BuilderConfig oob;
    oob.logGuid = Guid::parse("bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb");
    oob.logOffset = 7ULL * vhdx_audit::kMiB;
    oob.logLength = 2u * static_cast<std::uint32_t>(vhdx_audit::kMiB);  // ends 9 MiB > 8 MiB
    std::vector<std::uint8_t> oobImage = vhdx_test::buildCompliantImage(oob);
    const AuditReport oobReport = auditImage(oobImage);
    CHECK(oobReport.hasCode(Code::HeaderLogOutOfBounds));
}

void test_region_table_overlap() {
    std::vector<std::uint8_t> image = vhdx_test::buildCompliantImage();

    // RT1 entry[1] is BAT; its FileOffset field lives at RT1+0x40. Point the
    // BAT region at the same interval as the Metadata region. CRC is repaired so
    // the semantic overlap scan (not the checksum gate) must catch it.
    vhdx_test::putU64(image, vhdx_test::kRegionTable1Offset + 0x40,
                      vhdx_test::kMetadataRegionOffset);
    vhdx_test::recomputeRegionTableCrc(image, vhdx_test::kRegionTable1Offset);

    const AuditReport report = auditImage(image);
    if (!report.accepted()) std::cerr << report.summary();
    CHECK(report.hasCode(Code::RegionOverlap));
    CHECK(report.activeRegionTable == 0);
    CHECK(!report.accepted());
}

void test_region_invasion_and_alignment() {
    std::vector<std::uint8_t> image = vhdx_test::buildCompliantImage();

    // RT1 entry[0] is Metadata; FileOffset field at RT1+0x20.
    vhdx_test::putU64(image, vhdx_test::kRegionTable1Offset + 0x20, 0x50000ULL);
    vhdx_test::recomputeRegionTableCrc(image, vhdx_test::kRegionTable1Offset);

    const AuditReport report = auditImage(image);
    CHECK(report.hasCode(Code::RegionOffsetMisaligned));
    CHECK(report.hasCode(Code::RegionInvadesHeaderArea));
    CHECK(!report.accepted());
}

void test_region_table_checksum_corruption_uses_second_copy() {
    std::vector<std::uint8_t> image = vhdx_test::buildCompliantImage();
    image[vhdx_test::kRegionTable1Offset + 0x100] ^= 0x01u;

    const AuditReport report = auditImage(image);
    CHECK(report.hasCode(Code::RegionTableChecksumMismatch));
    CHECK(!report.regionTables[0].checksumOk);
    CHECK(report.regionTables[1].checksumOk);
    CHECK(report.activeRegionTable == 1);
    CHECK(report.regions.size() == 2);  // located from the valid copy
}

void test_region_entry_count_overflow() {
    std::vector<std::uint8_t> image = vhdx_test::buildCompliantImage();
    vhdx_test::putU32(image, vhdx_test::kRegionTable1Offset + 0x08, 2048);
    vhdx_test::recomputeRegionTableCrc(image, vhdx_test::kRegionTable1Offset);

    const AuditReport report = auditImage(image);
    CHECK(report.hasCode(Code::RegionEntryCountTooLarge));
    CHECK(!report.accepted());
}

void test_has_parent_external_differencing() {
    vhdx_test::BuilderConfig config;
    config.hasParent = true;
    std::vector<std::uint8_t> image = vhdx_test::buildCompliantImage(config);

    const AuditReport report = auditImage(image);
    if (!report.accepted()) std::cerr << report.summary();
    CHECK(report.metadata.hasParent);
    CHECK(report.metadata.hasParentLocator);
    CHECK(report.hasCode(Code::HasParentExternalDifferencing));
    CHECK(report.hasCode(Code::ParentHostPathLeak));
    bool seenHostPath = false;
    for (const std::string& path : report.metadata.parentPaths) {
        if (path.find("windows-base.vhdx") != std::string::npos &&
            path.find("C:\\") != std::string::npos) {
            seenHostPath = true;
        }
    }
    CHECK(seenHostPath);
    CHECK(!report.accepted());

    const std::string path = "vhdx_parent_fixture.vhdx";
    CHECK(vhdx_test::writeImageFile(image, path));
    const AuditReport fileReport = auditFile(path);
    CHECK(fileReport.hasCode(Code::HasParentExternalDifferencing));
    CHECK(fileReport.hasCode(Code::ParentHostPathLeak));
    std::remove(path.c_str());
}

void test_has_parent_flag_without_locator() {
    vhdx_test::BuilderConfig config;
    config.hasParent = true;
    std::vector<std::uint8_t> image = vhdx_test::buildCompliantImage(config);

    // Metadata entry index 5 is the Parent Locator (entries: FP, VDS, LSS,
    // PSS, VID, Parent). Zero its 32-byte table record.
    const std::size_t parentEntry =
        static_cast<std::size_t>(vhdx_test::kMetadataRegionOffset) + 32 + 5 * 32;
    std::fill(image.begin() + parentEntry, image.begin() + parentEntry + 32, 0);

    const AuditReport report = auditImage(image);
    CHECK(report.hasCode(Code::HasParentExternalDifferencing));
    CHECK(report.hasCode(Code::ParentLocatorMissing));
    CHECK(!report.accepted());
}

void test_bat_file_offset_out_of_bounds() {
    std::vector<std::uint8_t> image = vhdx_test::buildCompliantImage();

    // Entry[0] claims FileOffsetMB=100 (100 MiB), beyond the 8 MiB file.
    vhdx_test::putU64(image, vhdx_test::kBatRegionOffset,
                      (100ULL << 20) | 6ULL);

    const AuditReport report = auditImage(image);
    if (!report.accepted()) std::cerr << report.summary();
    CHECK(report.hasCode(Code::BatOffsetOutOfBounds));
    bool foundOobEntry = false;
    for (const BatEntryView& entry : report.bat.mappedEntries) {
        if (entry.index == 0 && entry.fileOffsetMB == 100) foundOobEntry = true;
    }
    CHECK(foundOobEntry);
    CHECK(!report.accepted());
}

void test_block_aliasing_duplicate_physical_offset() {
    std::vector<std::uint8_t> image = vhdx_test::buildCompliantImage();

    // Logical BAT entries 0 and 1 both point at FileOffsetMB=3 (0x300000),
    // the same physical extent -> Block Aliasing / interval conflict.
    vhdx_test::putU64(image, vhdx_test::kBatRegionOffset + 0 * 8,
                      (3ULL << 20) | 6ULL);
    vhdx_test::putU64(image, vhdx_test::kBatRegionOffset + 1 * 8,
                      (3ULL << 20) | 6ULL);

    const AuditReport report = auditImage(image);
    if (!report.accepted()) std::cerr << report.summary();
    CHECK(report.hasCode(Code::BatAliasDuplicateOffset));
    CHECK(report.hasCode(Code::BatPhysicalOverlap));
    CHECK(report.bat.duplicateOffsetGroups >= 1);
    CHECK(report.bat.overlapPairs >= 1);
    CHECK(!report.accepted());
}

void test_bad_file_magic_rejected() {
    std::vector<std::uint8_t> image = vhdx_test::buildCompliantImage();
    image[0] = 'X';
    const AuditReport report = auditImage(image);
    CHECK(report.hasCode(Code::FileMagicBad));
    CHECK(!report.fileMagicOk);
    CHECK(!report.accepted());
}

void test_invalid_block_size_values() {
    vhdx_test::BuilderConfig nonPowerOfTwo;
    nonPowerOfTwo.blockSize = 3u * static_cast<std::uint32_t>(vhdx_audit::kMiB);
    const AuditReport r1 = auditImage(vhdx_test::buildCompliantImage(nonPowerOfTwo));
    CHECK(r1.hasCode(Code::FileParametersBlockSizeInvalid));

    vhdx_test::BuilderConfig tooSmall;
    tooSmall.blockSize = 512u * 1024u;  // 512 KiB below the 1 MiB floor
    const AuditReport r2 = auditImage(vhdx_test::buildCompliantImage(tooSmall));
    CHECK(r2.hasCode(Code::FileParametersBlockSizeInvalid));

    vhdx_test::BuilderConfig tooLarge;
    tooLarge.blockSize = 512u * 1024u * 1024u;  // 512 MiB above 256 MiB ceiling
    const AuditReport r3 = auditImage(vhdx_test::buildCompliantImage(tooLarge));
    CHECK(r3.hasCode(Code::FileParametersBlockSizeInvalid));
}

void test_invalid_sector_sizes() {
    vhdx_test::BuilderConfig badLogical;
    badLogical.logicalSectorSize = 1024;
    const AuditReport r1 = auditImage(vhdx_test::buildCompliantImage(badLogical));
    CHECK(r1.hasCode(Code::LogicalSectorSizeInvalid));

    vhdx_test::BuilderConfig badPhysical;
    badPhysical.physicalSectorSize = 2048;
    const AuditReport r2 = auditImage(vhdx_test::buildCompliantImage(badPhysical));
    CHECK(r2.hasCode(Code::PhysicalSectorSizeInvalid));
}

void test_disk_size_alignment_and_quota() {
    vhdx_test::BuilderConfig unaligned;
    unaligned.virtualDiskSize = 4097;  // not a multiple of 512
    const AuditReport r1 = auditImage(vhdx_test::buildCompliantImage(unaligned));
    CHECK(r1.hasCode(Code::DiskSizeNotSectorAligned));

    AuditOptions tightQuota;
    tightQuota.maxVirtualDiskBytes = vhdx_audit::kMiB;  // compliant image has 4 MiB
    const AuditReport r2 =
        auditImage(vhdx_test::buildCompliantImage(), tightQuota);
    CHECK(r2.hasCode(Code::DiskSizeQuotaExceeded));
}

void test_metadata_magic_corruption() {
    std::vector<std::uint8_t> image = vhdx_test::buildCompliantImage();
    vhdx_test::putBytes(image, vhdx_test::kMetadataRegionOffset, "badmeta!", 8);
    const AuditReport report = auditImage(image);
    CHECK(report.hasCode(Code::MetadataMagicBad));
    CHECK(!report.metadata.tableMagicOk);
    CHECK(!report.accepted());
}

void test_legacy_file_parameters_guid_accepted() {
    vhdx_test::BuilderConfig config;
    config.useLegacyFileParametersGuid = true;
    const AuditReport report = auditImage(vhdx_test::buildCompliantImage(config));
    if (!report.accepted()) std::cerr << report.summary();
    CHECK(report.metadata.hasFileParameters);
    CHECK(report.metadata.blockSize == static_cast<std::uint32_t>(vhdx_audit::kMiB));
    CHECK(!report.hasCode(Code::MetadataRequiredItemMissing));
    CHECK(report.accepted());
}

void test_empty_and_truncated_inputs_are_safe() {
    const AuditReport empty = auditBytes(nullptr, 0);
    CHECK(!empty.accepted());
    CHECK(empty.hasCode(Code::FileTruncated));
    CHECK(empty.hasCode(Code::HeaderNoValidActive));
    CHECK(empty.hasCode(Code::RegionTableNoValid));

    // Exactly through the region table area (0x50000) but all zero: every
    // magic/checksum gate fails closed without any out-of-bounds access.
    const std::vector<std::uint8_t> truncated(0x50000, 0);
    const AuditReport report = auditImage(truncated);
    CHECK(!report.accepted());
    CHECK(report.hasCode(Code::FileMagicBad));
    CHECK(report.hasCode(Code::HeaderMagicBad));
    CHECK(report.hasCode(Code::RegionTableMagicBad));
    CHECK(report.activeHeader == -1);
    CHECK(report.activeRegionTable == -1);
}

}  // namespace

int main() {
    test_crc32c_known_vectors();
    test_guid_binary_encoding();
    test_compliant_dynamic_vhdx();
    test_audit_file_round_trip_and_missing_file();
    test_dual_header_sequence_fork();
    test_header_checksum_corruption_fallback();
    test_nonzero_log_guid_with_illegal_log_region();
    test_region_table_overlap();
    test_region_invasion_and_alignment();
    test_region_table_checksum_corruption_uses_second_copy();
    test_region_entry_count_overflow();
    test_has_parent_external_differencing();
    test_has_parent_flag_without_locator();
    test_bat_file_offset_out_of_bounds();
    test_block_aliasing_duplicate_physical_offset();
    test_bad_file_magic_rejected();
    test_invalid_block_size_values();
    test_invalid_sector_sizes();
    test_disk_size_alignment_and_quota();
    test_metadata_magic_corruption();
    test_legacy_file_parameters_guid_accepted();
    test_empty_and_truncated_inputs_are_safe();

    std::cout << "VHDX audit unit tests: " << g_checks << " checks, "
              << g_failures << " failure(s)\n";
    return g_failures == 0 ? 0 : 1;
}
