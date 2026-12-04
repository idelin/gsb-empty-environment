#include "test_helpers.hpp"

#include <filesystem>

#ifndef OPENEXR_GUARD_DATA_DIR
#define OPENEXR_GUARD_DATA_DIR ""
#endif

using namespace openexr_guard;
using namespace exrgen;
using namespace ogtest;

TEST_CASE(valid_single_scanline_is_clean) {
    BuiltFile sample = buildScanlineSample(ScanlineSampleOptions{});
    Report report = scanBytes(sample.bytes);

    OG_CHECK(report.magicValid);
    OG_CHECK(report.tablesParsed);
    OG_CHECK_EQ(report.versionField, 2u);
    OG_CHECK_EQ(report.parts.size(), 1u);
    OG_CHECK_EQ(report.parts[0].chunkCount, 3u);
    OG_CHECK_EQ(report.parts[0].width, 4u);
    OG_CHECK_EQ(report.parts[0].height, 3u);
    OG_CHECK_EQ(report.parts[0].pixelCount, 12u);
    expectClean(report);

    // String overload must see the same bytes.
    std::string asString(reinterpret_cast<const char*>(sample.bytes.data()),
                         sample.bytes.size());
    Report fromString = scanString(asString);
    expectClean(fromString);
}

TEST_CASE(valid_single_tiled_is_clean) {
    BuiltFile sample = buildTiledSample(TileSampleOptions{});
    Report report = scanBytes(sample.bytes);

    OG_CHECK_EQ(report.flags, kFlagTiled);
    OG_CHECK_EQ(report.parts.size(), 1u);
    OG_CHECK(report.parts[0].tiled);
    OG_CHECK_EQ(report.parts[0].tileSizeX, 4);
    OG_CHECK_EQ(report.parts[0].tileSizeY, 4);
    OG_CHECK_EQ(report.parts[0].chunkCount, 4u);
    OG_CHECK_EQ(report.parts[0].pixelCount, 64u);
    expectClean(report);
}

TEST_CASE(valid_multipart_scanline_and_tiled_is_clean) {
    std::vector<MultiPartPartSpec> specs;
    MultiPartPartSpec scanPart;
    scanPart.name = "scan-part";
    scanPart.tiled = false;
    specs.push_back(scanPart);

    MultiPartPartSpec tilePart;
    tilePart.name = "tile-part";
    tilePart.tiled = true;
    specs.push_back(tilePart);

    BuiltFile sample = buildMultiPartSample(specs);
    Report report = scanBytes(sample.bytes);

    OG_CHECK(report.magicValid);
    OG_CHECK(report.tablesParsed);
    OG_CHECK_EQ(report.versionField, 2u | kFlagMultiPart);
    OG_CHECK_EQ(report.parts.size(), 2u);
    OG_CHECK_EQ(report.parts[0].name, std::string("scan-part"));
    OG_CHECK_EQ(report.parts[1].name, std::string("tile-part"));
    OG_CHECK_EQ(report.parts[0].chunkCount, 3u);
    OG_CHECK_EQ(report.parts[1].chunkCount, 4u);
    OG_CHECK(!report.parts[0].tiled);
    OG_CHECK(report.parts[1].tiled);
    expectClean(report);
}

TEST_CASE(valid_scanline_negative_coordinates_are_clean) {
    ScanlineSampleOptions options;
    options.xMin = -10;
    options.yMin = -5;
    options.xMax = 2;
    options.yMax = 1; // 13 x 7
    BuiltFile sample = buildScanlineSample(options);
    Report report = scanBytes(sample.bytes);

    OG_CHECK_EQ(report.parts[0].width, 13u);
    OG_CHECK_EQ(report.parts[0].height, 7u);
    OG_CHECK_EQ(report.parts[0].pixelCount, 91u);
    OG_CHECK_EQ(report.parts[0].dataWindow.xMin, -10);
    expectClean(report);
}

TEST_CASE(legal_decreasing_y_reverse_offsets_only_warns) {
    ScanlineSampleOptions options;
    options.lineOrder = 1;
    options.reversePhysicalOrder = true;
    BuiltFile sample = buildScanlineSample(options);
    Report report = scanBytes(sample.bytes);

    OG_CHECK(report.accepted());
    OG_CHECK(report.hasWarnings());
    OG_CHECK_EQ(countCode(report, Code::OffsetTableReversed), 2);
    OG_CHECK_EQ(report.warningCount(), 2u);
    const Finding* finding = findCode(report, Code::OffsetTableReversed);
    OG_REQUIRE(finding != nullptr);
    OG_CHECK_EQ(finding->severity, Severity::Warning);
}

TEST_CASE(generated_fixture_files_are_classified) {
    const std::string directory = OPENEXR_GUARD_DATA_DIR;
    if (directory.empty() || !std::filesystem::exists(directory)) {
        std::printf("  (skipping data-dir fixture scan: %s missing)\n",
                    directory.c_str());
        return;
    }

    int validFiles = 0;
    int malformedFiles = 0;
    for (const auto& entry :
         std::filesystem::directory_iterator(directory)) {
        if (!entry.is_regular_file() ||
            entry.path().extension() != ".exr") {
            continue;
        }
        const std::string fileName = entry.path().filename().string();
        Report report = scanFile(entry.path().string());

        if (fileName.rfind("valid_", 0) == 0) {
            ++validFiles;
            if (fileName == "valid_decreasing_scanline.exr") {
                // Legal DECREASING_Y layout: reverse offset order is a
                // warning, not an error.
                OG_CHECK(report.accepted());
                OG_CHECK(report.hasCode(Code::OffsetTableReversed));
                continue;
            }
            if (!report.accepted() || report.hasWarnings()) {
                std::cerr << "Fixture " << fileName << " expected clean:\n"
                          << report.text();
            }
            OG_CHECK(report.accepted());
            OG_CHECK(!report.hasWarnings());
        } else if (fileName.rfind("malformed_", 0) == 0) {
            ++malformedFiles;
            OG_CHECK(report.hasErrors() || report.hasWarnings());
        }
    }
    OG_CHECK(validFiles >= 4);
    OG_CHECK(malformedFiles >= 8);
}
