#include "test_framework.hpp"
#include "fixture_builder.hpp"

#include "udif_guard/udif_guard.hpp"

#include <string>
#include <vector>

using namespace udif_guard;
using namespace dmgtest;

TEST_CASE(mish_parses_header_and_all_forty_byte_entries) {
    const std::vector<ChunkSpec> chunks = {
        {kChunkZero, 0, 8, 0, 0},
        {kChunkRaw, 8, 4, 0, 2048},
        {kChunkZlib, 12, 16, 2048, 128},
        {kChunkBzip2, 28, 8, 2176, 96},
        {kChunkLzfse, 36, 8, 2272, 160},
    };
    Bytes blob = build_mish(chunks, 0, 44);

    std::vector<Finding> findings;
    MishTable table = parse_mish_blob(blob.data(), blob.size(), findings);

    CHECK(findings.empty());
    CHECK_EQ(table.magic, kMishMagic);
    CHECK_EQ(table.version, 1u);
    CHECK_EQ(table.first_sector, 0ULL);
    CHECK_EQ(table.sector_count, 44ULL);
    CHECK_EQ(table.number_of_chunks, 6u);  // 5 descriptors + END
    CHECK(table.table_complete);
    CHECK(table.end_marker_found);
    CHECK_EQ(table.end_marker_index, 5u);
    CHECK_EQ(table.entries.size(), 6u);

    CHECK_EQ(table.entries[0].type_raw, kChunkZero);
    CHECK_EQ(table.entries[0].sector_count, 8ULL);
    CHECK_EQ(table.entries[0].expanded_bytes, 4096ULL);

    CHECK_EQ(table.entries[1].type_raw, kChunkRaw);
    CHECK_EQ(table.entries[1].sector_offset, 8ULL);
    CHECK_EQ(table.entries[1].logical_start, 8ULL);
    CHECK_EQ(table.entries[1].logical_end, 12ULL);
    CHECK(table.entries[1].physical_range_valid);
    CHECK_EQ(table.entries[1].physical_end_relative, 2048ULL);

    CHECK_EQ(table.entries[2].type_raw, kChunkZlib);
    CHECK(table.entries[2].expansion_ratio > 60.0);

    CHECK_EQ(table.entries[3].type_raw, kChunkBzip2);
    CHECK_EQ(table.entries[4].type_raw, kChunkLzfse);
    CHECK_EQ(table.entries[5].type_raw, kChunkEndMarker);
}

TEST_CASE(mish_bad_magic_is_reported) {
    Bytes blob = build_mish({{kChunkRaw, 0, 1, 0, 512}}, 0, 1);
    blob[0] = 0x00;
    std::vector<Finding> findings;
    MishTable table = parse_mish_blob(blob.data(), blob.size(), findings);
    CHECK(!findings.empty());
    CHECK(findings[0].code == FindingCode::MishBadMagic);
    CHECK_EQ(table.entries.size(), 0u);
}

TEST_CASE(mish_truncated_header_is_reported) {
    Bytes blob(32, 0x01);
    std::vector<Finding> findings;
    parse_mish_blob(blob.data(), blob.size(), findings);
    bool found = false;
    for (const Finding& f : findings) {
        if (f.code == FindingCode::MishHeaderTruncated) found = true;
    }
    CHECK(found);
}

TEST_CASE(mish_declared_count_beyond_blob_is_truncation) {
    Bytes blob = build_mish(
        {{kChunkRaw, 0, 4, 0, 2048}, {kChunkZlib, 4, 8, 2048, 128}},
        0, 12, 6, false);
    std::vector<Finding> findings;
    MishTable table = parse_mish_blob(blob.data(), blob.size(), findings);
    CHECK(!table.table_complete);
    CHECK(!table.end_marker_found);
    bool truncated = false;
    for (const Finding& f : findings) {
        if (f.code == FindingCode::MishTableTruncated) truncated = true;
    }
    CHECK(truncated);
    // Available full entries are still parsed for auditing.
    CHECK_EQ(table.entries.size(), 2u);
}

TEST_CASE(mish_missing_end_marker_is_detected) {
    Bytes blob = build_mish(
        {{kChunkRaw, 0, 4, 0, 2048}, {kChunkZlib, 4, 8, 2048, 128}},
        0, 12, 0, false);
    std::vector<Finding> findings;
    MishTable table = parse_mish_blob(blob.data(), blob.size(), findings);
    CHECK(table.table_complete);
    CHECK(!table.end_marker_found);
    bool missing = false;
    for (const Finding& f : findings) {
        if (f.code == FindingCode::MishMissingEndMarker) missing = true;
    }
    CHECK(missing);
}

TEST_CASE(mish_early_end_marker_is_smuggling) {
    Bytes blob = build_mish(
        {{kChunkRaw, 0, 2, 0, 1024},
         {kChunkEndMarker, 0, 0, 0, 0},
         {kChunkZlib, 2, 8, 1024, 64}},
        0, 10, 3, false);
    std::vector<Finding> findings;
    MishTable table = parse_mish_blob(blob.data(), blob.size(), findings);
    CHECK(table.end_marker_found);
    CHECK_EQ(table.end_marker_index, 1u);
    bool early = false;
    for (const Finding& f : findings) {
        if (f.code == FindingCode::MishEarlyEndMarker) early = true;
    }
    CHECK(early);
    // The smuggled trailing descriptor is still parsed.
    CHECK_EQ(table.entries.size(), 3u);
    CHECK_EQ(table.entries[2].type_raw, kChunkZlib);
}

TEST_CASE(mish_trailing_blob_bytes_are_warned) {
    Bytes blob = build_mish({{kChunkRaw, 0, 1, 0, 512}}, 0, 1);
    blob.insert(blob.end(), 7, 0xEE);
    std::vector<Finding> findings;
    parse_mish_blob(blob.data(), blob.size(), findings);
    bool trailing = false;
    for (const Finding& f : findings) {
        if (f.code == FindingCode::MishTrailingBytes &&
            f.severity == Severity::Warning) {
            trailing = true;
        }
    }
    CHECK(trailing);
}

TEST_CASE(xml_extraction_selects_blkx_and_skips_plist_data) {
    Bytes mish = build_mish({{kChunkZero, 0, 1, 0, 0}}, 0, 1);
    const std::string xml = build_plist({mish}, true);
    std::vector<Finding> findings;
    std::vector<MishTable> tables = extract_mish_tables(
        reinterpret_cast<const std::uint8_t*>(xml.data()), xml.size(),
        findings);
    CHECK(findings.empty());
    CHECK_EQ(tables.size(), 1u);
    CHECK_EQ(tables[0].magic, kMishMagic);
}

TEST_CASE(xml_bad_base64_in_blkx_is_reported) {
    const std::string xml =
        "<plist><dict><key>resource-fork</key><dict><key>blkx</key>"
        "<array><dict><key>Data</key><data>\n@@bad@@\n</data></dict>"
        "</array></dict></dict></plist>";
    std::vector<Finding> findings;
    std::vector<MishTable> tables = extract_mish_tables(
        reinterpret_cast<const std::uint8_t*>(xml.data()), xml.size(),
        findings);
    CHECK_EQ(tables.size(), 0u);
    bool b64 = false;
    for (const Finding& f : findings) {
        if (f.code == FindingCode::Base64DecodeError) b64 = true;
    }
    CHECK(b64);
}

TEST_CASE(chunk_type_names_and_known_tags) {
    CHECK_EQ(chunk_type_name(kChunkZero), std::string("zero"));
    CHECK_EQ(chunk_type_name(kChunkRaw), std::string("raw"));
    CHECK_EQ(chunk_type_name(kChunkZlib), std::string("zlib"));
    CHECK_EQ(chunk_type_name(kChunkBzip2), std::string("bzip2"));
    CHECK_EQ(chunk_type_name(kChunkLzfse), std::string("lzfse"));
    CHECK_EQ(chunk_type_name(kChunkEndMarker), std::string("end"));
    CHECK(is_known_chunk_type(kChunkLzfse));
    CHECK(!is_known_chunk_type(0x12345678u));
    CHECK(chunk_carries_sectors(kChunkZlib));
    CHECK(!chunk_carries_sectors(kChunkEndMarker));
    CHECK(chunk_has_physical_payload(kChunkBzip2));
    CHECK(!chunk_has_physical_payload(kChunkZero));
}
