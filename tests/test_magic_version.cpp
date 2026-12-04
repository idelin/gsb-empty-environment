#include "test_helpers.hpp"

using namespace openexr_guard;
using namespace exrgen;
using namespace ogtest;

TEST_CASE(magic_and_truncation_handling) {
    OG_CHECK(scanBytes(std::vector<std::uint8_t>{})
                 .hasCode(Code::FileTooShort));
    OG_CHECK(scanBytes(std::vector<std::uint8_t>{0x76, 0x2F})
                 .hasCode(Code::FileTooShort));

    std::vector<std::uint8_t> badMagic = {0x00, 0x00, 0x00, 0x00,
                                          0x02, 0x00, 0x00, 0x00};
    Report bad = scanBytes(badMagic);
    OG_CHECK(bad.hasCode(Code::MagicMismatch));
    OG_CHECK(!bad.magicValid);
    OG_CHECK(!bad.accepted());
    OG_CHECK_EQ(bad.parts.size(), 0u);

    std::vector<std::uint8_t> truncatedVersion = {0x76, 0x2F, 0x31, 0x01,
                                                   0x02, 0x00};
    OG_CHECK(scanBytes(truncatedVersion).hasCode(Code::FileTooShort));

    // Correct magic but garbage after it must not crash.
    std::vector<std::uint8_t> magicOnly = {0x76, 0x2F, 0x31, 0x01,
                                            0x02, 0x00, 0x00, 0x00,
                                            0xFF, 0xFF};
    Report report = scanBytes(magicOnly);
    OG_CHECK(!report.accepted());
}

TEST_CASE(unsupported_version_number_is_rejected) {
    BuiltFile sample = buildScanlineSample(ScanlineSampleOptions{});
    patchU8(sample.bytes, 4, 1); // low byte of version field -> format v1
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::UnsupportedFileVersion));
    OG_CHECK(!report.accepted());
}

TEST_CASE(unknown_reserved_flag_bits_are_rejected) {
    BuiltFile sample = buildScanlineSample(ScanlineSampleOptions{});
    patchU32(sample.bytes, 4, 0x00000102u); // version 2 + reserved bit 8
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::UnknownVersionFlag));
    OG_CHECK(!report.accepted());

    Config lenient;
    lenient.rejectUnknownVersionFlags = false;
    Report warningOnly = scanBytes(sample.bytes, lenient);
    const Finding* finding = findCode(warningOnly, Code::UnknownVersionFlag);
    OG_REQUIRE(finding != nullptr);
    OG_CHECK_EQ(finding->severity, Severity::Warning);
}

TEST_CASE(multi_part_flag_on_single_part_layout_conflicts) {
    BuiltFile sample = buildScanlineSample(ScanlineSampleOptions{});
    patchU32(sample.bytes, 4, 2u | kFlagMultiPart);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::VersionFlagConflict));
    OG_CHECK(!report.accepted());
}

TEST_CASE(multi_part_flag_without_chunk_count_is_rejected) {
    Writer out;
    out.magicVersion(2u | kFlagMultiPart);

    for (const std::string& name : {"alpha", "beta"}) {
        Writer header;
        writeCommonAttributes(header, CommonHeaderOptions{});
        header.attribute("name", "string", stringValue(name));
        header.endHeader();
        out.bytes.insert(out.bytes.end(), header.bytes.begin(),
                         header.bytes.end());
    }
    out.u8(0); // extra header-component terminator, no offset tables

    Report report = scanBytes(out.take());
    OG_CHECK(report.hasCode(Code::MultiPartMissingRequiredAttribute));
    OG_CHECK(report.hasCode(Code::OffsetTableTruncated));
    OG_CHECK(!report.accepted());
}

TEST_CASE(deep_flag_without_deep_type_conflicts) {
    ScanlineSampleOptions options;
    options.writeTypeAttribute = true;
    options.versionFlags = kFlagDeep;
    BuiltFile sample = buildScanlineSample(options);
    // The builder writes type="scanlineimage", so the DEEP flag contradicts.
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::DeepFlagWithoutDeepPart));
    OG_CHECK(!report.accepted());
}

TEST_CASE(deep_type_without_deep_flag_conflicts) {
    Writer out;
    out.magicVersion(2u); // no DEEP flag
    Writer header;
    writeCommonAttributes(header, CommonHeaderOptions{});
    header.attribute("type", "string", stringValue("deepscanline"));
    header.endHeader();
    out.bytes.insert(out.bytes.end(), header.bytes.begin(),
                     header.bytes.end());
    Report report = scanBytes(out.take());
    OG_CHECK(report.hasCode(Code::DeepPartWithoutDeepFlag));
    OG_CHECK(!report.accepted());
}

TEST_CASE(tiled_flag_contradicts_scanline_type) {
    ScanlineSampleOptions options;
    options.writeTypeAttribute = true;
    options.versionFlags = kFlagTiled;
    BuiltFile sample = buildScanlineSample(options);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::VersionFlagConflict));
    OG_CHECK(!report.accepted());
}

TEST_CASE(duplicate_part_names_are_rejected) {
    std::vector<MultiPartPartSpec> specs(2);
    specs[0].name = "same-name";
    specs[1].name = "same-name";
    BuiltFile sample = buildMultiPartSample(specs);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::PartNameDuplicate));
    OG_CHECK(!report.accepted());
}

TEST_CASE(non_image_flag_requires_chunk_count) {
    BuiltFile sample = buildScanlineSample(ScanlineSampleOptions{});
    patchU32(sample.bytes, 4, 2u | kFlagNonImage);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::MultiPartMissingRequiredAttribute));
    OG_CHECK(!report.accepted());
}
