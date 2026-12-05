#include "udif_guard/udif_guard.hpp"

#include <cstring>
#include <sstream>

#include "codec.hpp"

namespace udif_guard {

namespace {

void add_finding(std::vector<Finding>& findings, FindingCode code,
                 Severity severity, std::string message,
                 std::uint64_t table_index, std::uint64_t chunk_index,
                 std::uint64_t offset = 0) {
    Finding finding;
    finding.code = code;
    finding.severity = severity;
    finding.message = std::move(message);
    finding.offset = offset;
    finding.table_index = table_index;
    finding.chunk_index = chunk_index;
    findings.push_back(std::move(finding));
}

std::string hex8(std::uint32_t value) {
    static const char* kDigits = "0123456789abcdef";
    std::string out = "0x";
    for (int i = 7; i >= 0; --i) {
        out.push_back(kDigits[(value >> (4 * i)) & 0xFu]);
    }
    return out;
}

}  // namespace

std::string chunk_type_name(std::uint32_t type_raw) {
    switch (type_raw) {
        case kChunkZero: return "zero";
        case kChunkRaw: return "raw";
        case kChunkIgnore: return "ignore";
        case kChunkComment: return "comment";
        case kChunkZlib: return "zlib";
        case kChunkBzip2: return "bzip2";
        case kChunkLzfse: return "lzfse";
        case kChunkEndMarker: return "end";
        default: return "unknown_" + hex8(type_raw);
    }
}

bool is_known_chunk_type(std::uint32_t type_raw) {
    switch (type_raw) {
        case kChunkZero:
        case kChunkRaw:
        case kChunkIgnore:
        case kChunkComment:
        case kChunkZlib:
        case kChunkBzip2:
        case kChunkLzfse:
        case kChunkEndMarker:
            return true;
        default:
            return false;
    }
}

bool chunk_carries_sectors(std::uint32_t type_raw) {
    return type_raw != kChunkEndMarker && type_raw != kChunkComment;
}

bool chunk_has_physical_payload(std::uint32_t type_raw) {
    return type_raw == kChunkRaw || type_raw == kChunkZlib ||
           type_raw == kChunkBzip2 || type_raw == kChunkLzfse;
}

MishTable parse_mish_blob(const std::uint8_t* blob, std::size_t len,
                          std::vector<Finding>& findings,
                          bool strict_unknown_types,
                          std::uint64_t table_index) {
    MishTable table;
    table.blob_size = len;

    if (blob == nullptr || len < kMishHeaderSize) {
        std::ostringstream message;
        message << "mish block table at blkx[" << table_index
                << "] is truncated: need " << kMishHeaderSize
                << " header bytes, have " << len;
        add_finding(findings, FindingCode::MishHeaderTruncated, Severity::Error,
                    message.str(), table_index, kInvalidIndex, len);
        return table;
    }

    table.magic = codec::be32(blob + 0);
    table.version = codec::be32(blob + 4);
    table.first_sector = codec::be64(blob + 8);
    table.sector_count = codec::be64(blob + 16);
    table.data_start = codec::be32(blob + 24);
    table.buffers_needed = codec::be32(blob + 28);
    table.number_of_chunks = codec::be32(blob + 32);
    table.reserved = codec::be32(blob + 36);
    std::memcpy(table.checksum, blob + 40, sizeof(table.checksum));

    if (table.magic != kMishMagic) {
        add_finding(findings, FindingCode::MishBadMagic, Severity::Error,
                    "mish magic mismatch: expected 0x6d697368 ('mish'), got " +
                        hex8(table.magic),
                    table_index, kInvalidIndex, 0);
        return table;
    }

    if (table.version != 1u) {
        add_finding(findings, FindingCode::MishBadVersion, Severity::Warning,
                    "mish version " + std::to_string(table.version) +
                        " is not the documented version 1",
                    table_index, kInvalidIndex, 4);
    }

    std::uint64_t entry_array_bytes = 0;
    std::uint64_t declared_total = 0;
    bool count_mul_ok =
        codec::mul_u64(static_cast<std::uint64_t>(table.number_of_chunks),
                       kChunkEntrySize, &entry_array_bytes);
    bool total_add_ok = count_mul_ok &&
                        codec::add_u64(kMishHeaderSize, entry_array_bytes,
                                       &declared_total);

    bool table_complete = total_add_ok &&
                          declared_total <= static_cast<std::uint64_t>(len);
    table.table_complete = table_complete;

    if (!total_add_ok) {
        add_finding(findings, FindingCode::MishEntryCountOverflow,
                    Severity::Error,
                    "NumberOfBlockChunks=" +
                        std::to_string(table.number_of_chunks) +
                        " makes the 40-byte entry array exceed uint64 range",
                    table_index, kInvalidIndex, 32);
    } else if (!table_complete) {
        std::ostringstream message;
        message << "mish table blkx[" << table_index
                << "] entry array truncated: header + "
                << table.number_of_chunks << " entries need "
                << declared_total << " bytes but blob has " << len;
        add_finding(findings, FindingCode::MishTableTruncated, Severity::Error,
                    message.str(), table_index, kInvalidIndex, len);
    }

    const std::size_t available_entries =
        (len - kMishHeaderSize) / kChunkEntrySize;
    std::size_t entries_to_parse = available_entries;
    if (table_complete) {
        entries_to_parse = table.number_of_chunks;
    }

    for (std::size_t i = 0; i < entries_to_parse; ++i) {
        const std::uint8_t* entry =
            blob + kMishHeaderSize + i * kChunkEntrySize;
        ChunkEntry chunk;
        chunk.type_raw = codec::be32(entry + 0);
        chunk.reserved = codec::be32(entry + 4);
        chunk.sector_offset = codec::be64(entry + 8);
        chunk.sector_count = codec::be64(entry + 16);
        chunk.compressed_offset = codec::be64(entry + 24);
        chunk.compressed_length = codec::be64(entry + 32);

        std::uint64_t logical_start = 0;
        std::uint64_t logical_end = 0;
        if (codec::add_u64(table.first_sector, chunk.sector_offset,
                           &logical_start) &&
            codec::add_u64(logical_start, chunk.sector_count,
                            &logical_end)) {
            chunk.logical_range_valid = true;
            chunk.logical_start = logical_start;
            chunk.logical_end = logical_end;
        }

        std::uint64_t physical_end = 0;
        if (codec::add_u64(chunk.compressed_offset, chunk.compressed_length,
                           &physical_end)) {
            chunk.physical_range_valid = true;
            chunk.physical_end_relative = physical_end;
        }

        std::uint64_t expanded = 0;
        if (codec::mul_u64(chunk.sector_count, kSectorSize, &expanded)) {
            chunk.expanded_bytes_valid = true;
            chunk.expanded_bytes = expanded;
            if (chunk.compressed_length != 0) {
                chunk.expansion_ratio =
                    static_cast<double>(expanded) /
                    static_cast<double>(chunk.compressed_length);
            }
        }

        if (chunk.type_raw == kChunkEndMarker) {
            table.end_marker_found = true;
            if (table.end_marker_index == static_cast<std::size_t>(-1)) {
                table.end_marker_index = i;
            }
        } else if (!is_known_chunk_type(chunk.type_raw)) {
            add_finding(
                findings, FindingCode::UnknownChunkType,
                strict_unknown_types ? Severity::Error : Severity::Warning,
                "blkx[" + std::to_string(table_index) + "].chunk[" +
                    std::to_string(i) +
                    "] uses unrecognized compression/type tag " +
                    hex8(chunk.type_raw),
                table_index, static_cast<std::uint64_t>(i),
                kMishHeaderSize + i * kChunkEntrySize);
        }

        table.entries.push_back(chunk);
    }

    if (table_complete) {
        if (!table.end_marker_found) {
            add_finding(
                findings, FindingCode::MishMissingEndMarker, Severity::Error,
                "blkx[" + std::to_string(table_index) +
                    "] has no 0xFFFFFFFF end marker among " +
                    std::to_string(table.number_of_chunks) +
                    " declared 40-byte entries (smuggled table without "
                    "terminator)",
                table_index, kInvalidIndex,
                kMishHeaderSize +
                    static_cast<std::uint64_t>(table.number_of_chunks) *
                        kChunkEntrySize);
        } else if (table.end_marker_index + 1 < table.number_of_chunks) {
            add_finding(
                findings, FindingCode::MishEarlyEndMarker, Severity::Error,
                "blkx[" + std::to_string(table_index) +
                    "] end marker at entry " +
                    std::to_string(table.end_marker_index) +
                    " but the table declares " +
                    std::to_string(table.number_of_chunks) +
                    " entries; " +
                    std::to_string(table.number_of_chunks -
                                    table.end_marker_index - 1) +
                    " descriptor(s) follow the marker and can be hidden from "
                    "naive parsers",
                table_index,
                static_cast<std::uint64_t>(table.end_marker_index),
                kMishHeaderSize +
                    static_cast<std::uint64_t>(table.end_marker_index) *
                        kChunkEntrySize);
        }

        if (declared_total < len) {
            add_finding(
                findings, FindingCode::MishTrailingBytes, Severity::Warning,
                "blkx[" + std::to_string(table_index) +
                    "] blob has " + std::to_string(len - declared_total) +
                    " trailing byte(s) after the declared entry array",
                table_index, kInvalidIndex, declared_total);
        }
    } else if (table.end_marker_found &&
               table.end_marker_index + 1 < table.entries.size()) {
        add_finding(
            findings, FindingCode::MishEarlyEndMarker, Severity::Error,
            "blkx[" + std::to_string(table_index) +
                "] contains an 0xFFFFFFFF marker followed by further parsed "
                "descriptors in the truncated blob",
            table_index,
            static_cast<std::uint64_t>(table.end_marker_index),
            kMishHeaderSize +
                static_cast<std::uint64_t>(table.end_marker_index) *
                    kChunkEntrySize);
    }

    return table;
}

std::vector<MishTable> extract_mish_tables(const std::uint8_t* xml,
                                           std::size_t xml_len,
                                           std::vector<Finding>& findings,
                                           bool strict_unknown_types) {
    std::vector<MishTable> tables;
    std::vector<codec::XmlDataBlock> data_blocks =
        codec::extract_data_blocks(xml, xml_len);

    std::uint64_t table_ordinal = 0;
    for (std::size_t block_index = 0; block_index < data_blocks.size();
         ++block_index) {
        bool decode_ok = false;
        std::vector<std::uint8_t> blob =
            codec::base64_decode(data_blocks[block_index].text, &decode_ok);
        if (!decode_ok) {
            add_finding(findings, FindingCode::Base64DecodeError,
                        Severity::Error,
                        "XML <data> block #" + std::to_string(block_index) +
                            " is not valid base64",
                        kInvalidIndex, kInvalidIndex, 0);
            continue;
        }
        const bool looks_like_mish =
            blob.size() >= 4 && codec::be32(blob.data()) == kMishMagic;
        const bool in_blkx_section =
            data_blocks[block_index].context == "blkx";
        if (!in_blkx_section && !looks_like_mish) {
            // Non-blkx <data> blocks (e.g. the embedded partition plist under
            // <key>plst</key>) are expected and silently skipped.
            continue;
        }
        // A <data> inside the blkx array is always parsed as a mish table,
        // even when its magic is corrupted so MishBadMagic is reported.
        MishTable table = parse_mish_blob(
            blob.data(), blob.size(), findings, strict_unknown_types,
            table_ordinal);
        table.source_data_index = block_index;
        tables.push_back(std::move(table));
        ++table_ordinal;
    }

    if (tables.empty()) {
        add_finding(findings, FindingCode::BlkxMishNotFound, Severity::Error,
                    "XML metadata contains no base64 <data> block decoding to "
                    "a 'mish' blkx table",
                    kInvalidIndex, kInvalidIndex, 0);
    }
    return tables;
}

}  // namespace udif_guard
