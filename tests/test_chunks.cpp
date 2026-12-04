#include "test_helpers.hpp"

using namespace openexr_guard;
using namespace exrgen;
using namespace ogtest;

TEST_CASE(scanline_y_out_of_range_warns_without_error) {
    BuiltFile sample = buildScanlineSample(ScanlineSampleOptions{});
    PartLayout& layout = sample.parts[0];
    // Chunk 1 header: y field at offset +0.
    patchI32(sample.bytes, layout.chunkHeaderOffsets[1], 999);
    Report report = scanBytes(sample.bytes);
    const Finding* finding =
        findCode(report, Code::ScanlineCoordinateOutOfRange);
    OG_REQUIRE(finding != nullptr);
    OG_CHECK_EQ(finding->severity, Severity::Warning);
    OG_CHECK(report.accepted());
    OG_CHECK(report.hasCode(Code::ScanlineCoordinateSequenceMismatch));
}

TEST_CASE(tile_coordinate_out_of_range_warns) {
    BuiltFile sample = buildTiledSample(TileSampleOptions{});
    PartLayout& layout = sample.parts[0];
    // Tile chunk header: tx at +0, ty +4, levelX +8, levelY +12, size +16.
    patchI32(sample.bytes, layout.chunkHeaderOffsets[0] + 0, 50);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::TileCoordinateOutOfRange));
    OG_CHECK(report.hasCode(Code::TileCoordinateSequenceMismatch));
    OG_CHECK(report.accepted());
}

TEST_CASE(negative_tile_coordinate_warns) {
    BuiltFile sample = buildTiledSample(TileSampleOptions{});
    PartLayout& layout = sample.parts[0];
    patchI32(sample.bytes, layout.chunkHeaderOffsets[0] + 0, -1);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::TileCoordinateOutOfRange));
    OG_CHECK(report.accepted());
}

TEST_CASE(huge_scanline_geometry_triggers_decompression_warning) {
    ScanlineSampleOptions options;
    options.xMin = 0;
    options.xMax = 19'999'999; // width 20,000,000
    options.yMin = 0;
    options.yMax = 3;
    options.channels = {{"R", 2}, {"G", 2}, {"B", 2}, {"A", 2}}; // FLOAT
    options.emptyPayload = true;
    BuiltFile sample = buildScanlineSample(options);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::ChunkDecompressedSizeTooLarge));
    OG_CHECK(report.errorCount() == 0);
}

TEST_CASE(huge_tile_descriptor_triggers_decompression_warning) {
    TileSampleOptions options;
    options.xMax = 65535;
    options.yMax = 65535;
    options.tileX = 65536;
    options.tileY = 65536;
    options.emptyPayload = true;
    BuiltFile sample = buildTiledSample(options);
    Config config;
    config.maxPixelCount = std::numeric_limits<std::uint64_t>::max();
    Report report = scanBytes(sample.bytes, config);
    OG_CHECK(report.hasCode(Code::ChunkDecompressedSizeTooLarge));
    OG_CHECK(report.errorCount() == 0);
}

TEST_CASE(small_chunk_byte_cap_triggers_warning) {
    BuiltFile sample = buildScanlineSample(ScanlineSampleOptions{});
    Config config;
    config.maxChunkUncompressedBytes = 10; // normal row needs 24 bytes
    Report report = scanBytes(sample.bytes, config);
    OG_CHECK(report.hasCode(Code::ChunkDecompressedSizeTooLarge));
    OG_CHECK(report.accepted());
}

TEST_CASE(generous_cap_suppresses_decompression_warning) {
    ScanlineSampleOptions options;
    options.xMax = 19'999'999;
    options.yMax = 3;
    options.channels = {{"R", 2}, {"G", 2}, {"B", 2}, {"A", 2}};
    options.emptyPayload = true;
    BuiltFile sample = buildScanlineSample(options);
    Config config;
    config.maxChunkUncompressedBytes =
        std::numeric_limits<std::uint64_t>::max();
    Report report = scanBytes(sample.bytes, config);
    OG_CHECK(!report.hasCode(Code::ChunkDecompressedSizeTooLarge));
    expectClean(report);
}

TEST_CASE(raw_chunk_size_exceeding_geometry_warns) {
    // 4x1 RGB HALF row has a 24-byte maximum raw footprint, but the chunk
    // declares 64 payload bytes that are actually present in the file.
    Writer out;
    out.magicVersion(2);
    Writer header;
    CommonHeaderOptions common;
    common.yMax = 0;
    writeCommonAttributes(header, common);
    header.endHeader();
    out.bytes.insert(out.bytes.end(), header.bytes.begin(),
                     header.bytes.end());

    const std::size_t tableOffset = out.position();
    out.u64(0);
    const std::size_t chunkOffset = out.position();
    out.patchU64(tableOffset, chunkOffset);
    out.i32(0); // y
    out.i32(64); // declared raw payload
    std::vector<std::uint8_t> padding(64, 0);
    out.bytes.insert(out.bytes.end(), padding.begin(), padding.end());

    Report report = scanBytes(out.take());
    const Finding* finding =
        findCode(report, Code::ChunkDeclaredSizeInconsistent);
    OG_REQUIRE(finding != nullptr);
    OG_CHECK_EQ(finding->severity, Severity::Warning);
    OG_CHECK(report.accepted());
}

TEST_CASE(chunk_checks_can_be_disabled) {
    BuiltFile sample = buildScanlineSample(ScanlineSampleOptions{});
    PartLayout& layout = sample.parts[0];
    patchI32(sample.bytes, layout.chunkHeaderOffsets[1], 999);
    Config config;
    config.enableChunkChecks = false;
    Report report = scanBytes(sample.bytes, config);
    OG_CHECK(!report.hasCode(Code::ScanlineCoordinateOutOfRange));
    expectClean(report);
}
