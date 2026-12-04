#include "test_helpers.hpp"

using namespace openexr_guard;
using namespace exrgen;
using namespace ogtest;

TEST_CASE(offset_beyond_eof_is_detected) {
    BuiltFile sample = buildScanlineSample(ScanlineSampleOptions{});
    PartLayout& layout = sample.parts[0];
    patchU64(sample.bytes, layout.tableEntryOffsets[0], 0x10000000ull);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::OffsetOutOfBounds));
    OG_CHECK(!report.accepted());
}

TEST_CASE(offset_pointing_into_table_region_is_detected) {
    BuiltFile sample = buildScanlineSample(ScanlineSampleOptions{});
    PartLayout& layout = sample.parts[0];
    patchU64(sample.bytes, layout.tableEntryOffsets[0], 8);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::OffsetPointsBeforeTables));
    OG_CHECK(!report.accepted());
}

TEST_CASE(truncated_offset_table_is_detected) {
    Writer out;
    out.magicVersion(2u | kFlagMultiPart);
    Writer header;
    writeCommonAttributes(header, CommonHeaderOptions{});
    header.attribute("name", "string", stringValue("only"));
    header.attribute("chunkCount", "int", intValue(100));
    header.endHeader();
    out.bytes.insert(out.bytes.end(), header.bytes.begin(),
                     header.bytes.end());
    out.u8(0); // header component terminator; no table bytes follow
    Report report = scanBytes(out.take());
    OG_CHECK(report.hasCode(Code::OffsetTableTruncated));
    OG_CHECK(!report.accepted());
}

TEST_CASE(reversed_offset_table_is_rejected_for_increasing_y) {
    BuiltFile sample = buildScanlineSample(ScanlineSampleOptions{});
    PartLayout& layout = sample.parts[0];
    // Point entries at chunks in reverse physical order.
    patchU64(sample.bytes, layout.tableEntryOffsets[0],
             layout.chunkOffsets[2]);
    patchU64(sample.bytes, layout.tableEntryOffsets[1],
             layout.chunkOffsets[1]);
    patchU64(sample.bytes, layout.tableEntryOffsets[2],
             layout.chunkOffsets[0]);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::OffsetTableReversed));
    OG_CHECK_EQ(countCode(report, Code::OffsetTableReversed), 2);
    OG_CHECK(!report.hasCode(Code::ChunkRangeOverlap));
    OG_CHECK(!report.accepted());
}

TEST_CASE(duplicate_offset_entries_and_overlap_are_detected) {
    BuiltFile sample = buildScanlineSample(ScanlineSampleOptions{});
    PartLayout& layout = sample.parts[0];
    patchU64(sample.bytes, layout.tableEntryOffsets[1],
             layout.chunkOffsets[0]); // same start as entry 0
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::OffsetEntryDuplicate));
    OG_CHECK(report.hasCode(Code::ChunkRangeOverlap));
    OG_CHECK(!report.accepted());
}

TEST_CASE(chunk_data_declared_beyond_eof_is_detected) {
    BuiltFile sample = buildScanlineSample(ScanlineSampleOptions{});
    PartLayout& layout = sample.parts[0];
    // Scanline chunk: y (4 bytes) then dataSize (4 bytes).
    patchI32(sample.bytes, layout.chunkHeaderOffsets[0] + 4, 0x7FFFFFFF);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::ChunkDataOutOfBounds));
    OG_CHECK(!report.accepted());
}

TEST_CASE(negative_chunk_data_size_is_detected) {
    BuiltFile sample = buildScanlineSample(ScanlineSampleOptions{});
    PartLayout& layout = sample.parts[0];
    patchI32(sample.bytes, layout.chunkHeaderOffsets[0] + 4, -1);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::ChunkSizeNegative));
    OG_CHECK(!report.accepted());
}

TEST_CASE(truncated_chunk_header_is_detected) {
    BuiltFile sample = buildScanlineSample(ScanlineSampleOptions{});
    PartLayout& layout = sample.parts[0];
    patchU64(sample.bytes, layout.tableEntryOffsets[0],
             sample.bytes.size() - 3);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::ChunkHeaderTruncated));
    OG_CHECK(!report.accepted());
}

TEST_CASE(multipart_chunk_part_index_mismatch_is_detected) {
    std::vector<MultiPartPartSpec> specs(2);
    specs[0].name = "scan";
    specs[1].name = "tile";
    specs[1].tiled = true;
    BuiltFile sample = buildMultiPartSample(specs);
    // Part 1's first chunk starts with the part-number field.
    patchI32(sample.bytes, sample.parts[1].chunkHeaderOffsets[0], 0);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::ChunkPartIndexMismatch));
    OG_CHECK(!report.accepted());
}

TEST_CASE(multipart_offset_into_other_table_region_is_detected) {
    std::vector<MultiPartPartSpec> specs(2);
    specs[0].name = "scan";
    specs[1].name = "tile";
    specs[1].tiled = true;
    BuiltFile sample = buildMultiPartSample(specs);
    patchU64(sample.bytes, sample.parts[1].tableEntryOffsets[0],
             sample.parts[0].tableOffset);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::OffsetPointsBeforeTables));
    OG_CHECK(!report.accepted());
}

TEST_CASE(chunk_count_attribute_negative_is_detected) {
    Writer out;
    out.magicVersion(2u | kFlagMultiPart);
    Writer header;
    writeCommonAttributes(header, CommonHeaderOptions{});
    header.attribute("name", "string", stringValue("p"));
    header.attribute("chunkCount", "int", intValue(-7));
    header.endHeader();
    out.bytes.insert(out.bytes.end(), header.bytes.begin(),
                     header.bytes.end());
    out.u8(0);
    Report report = scanBytes(out.take());
    OG_CHECK(report.hasCode(Code::ChunkCountAttributeInvalid));
    OG_CHECK(!report.accepted());
}
