#include "internal.hpp"

#include <algorithm>
#include <cstring>

#include "dotnet_audit/detail/compressed_int.hpp"

namespace dotnet_audit {
namespace detail {
namespace {

constexpr u32 kBsjbSignature = 0x424A5342u;
constexpr u8 kHeapSizesStrings = 0x01u;
constexpr u8 kHeapSizesGuid = 0x02u;
constexpr u8 kHeapSizesBlob = 0x04u;
constexpr u8 kHeapSizesReservedMask = 0xF8u;
constexpr u64 kValidTableMask = (u64(1) << kTableCount) - 1u;

std::size_t simple_index_size(const MetadataContext& md,
                              SimpleTarget target) {
    const u8 table = simple_target_table(target);
    return md.row_counts[table] > 65535u ? 4u : 2u;
}

std::size_t coded_index_size(const MetadataContext& md, CodedToken token) {
    const CodedTokenInfo& info = coded_token_info(token);
    u32 max_rows = 0;
    for (u8 i = 0; i < info.table_count; ++i) {
        max_rows = std::max(max_rows, md.row_counts[info.tables[i]]);
    }
    const u32 threshold = 1u << (16u - info.tag_bits);
    return max_rows >= threshold ? 4u : 2u;
}

std::size_t column_width(const MetadataContext& md,
                         const ColumnSpec& column) {
    switch (column.kind) {
        case ColumnKind::U16:
            return 2u;
        case ColumnKind::U32:
            return 4u;
        case ColumnKind::StringIndex:
            return md.string_index_size;
        case ColumnKind::GuidIndex:
            return md.guid_index_size;
        case ColumnKind::BlobIndex:
            return md.blob_index_size;
        case ColumnKind::SimpleIndex:
            return simple_index_size(
                md, static_cast<SimpleTarget>(column.token));
        case ColumnKind::CodedIndex:
            return coded_index_size(
                md, static_cast<CodedToken>(column.token));
    }
    return 0u;
}

bool read_index(ByteReader& reader, std::size_t width, u32* value) {
    if (width == 2u) {
        u16 narrow = 0;
        if (!reader.read_u16(&narrow)) {
            return false;
        }
        *value = narrow;
        return true;
    }
    if (width == 4u) {
        return reader.read_u32(value);
    }
    return false;
}

}  // namespace

bool parse_metadata(ByteReader& reader, const PeContext& pe,
                    AuditReport* report, MetadataContext* md) {
    const std::size_t root_offset = pe.metadata_file_offset;
    const u32 metadata_size = pe.metadata_size;
    if (static_cast<u64>(root_offset) + metadata_size > reader.size()) {
        add_error(report, finding_code::kPeMetadataBounds,
                  "MetaData directory extends past end of image");
        return false;
    }

    ByteReader sub(reader.base() + root_offset, metadata_size);
    u32 signature = 0;
    u16 major_version = 0;
    u16 minor_version = 0;
    u32 reserved = 0;
    u32 version_length = 0;
    if (!sub.read_u32(&signature)) {
        add_error(report, finding_code::kMdBsjbSignature,
                  "truncated BSJB root header");
        return false;
    }
    if (signature != kBsjbSignature) {
        add_error(report, finding_code::kMdBsjbSignature,
                  "metadata root magic is not 0x424A5342 (BSJB)");
        return false;
    }
    if (!sub.read_u16(&major_version) || !sub.read_u16(&minor_version) ||
        !sub.read_u32(&reserved) || !sub.read_u32(&version_length)) {
        add_error(report, finding_code::kMdBsjbSignature,
                  "truncated BSJB root fixed fields");
        return false;
    }
    if (reserved != 0u) {
        add_error(report, finding_code::kMdReserved,
                  "BSJB root Reserved field must be zero");
        return false;
    }
    (void)major_version;
    (void)minor_version;

    if (version_length == 0u || version_length > 1024u ||
        version_length > sub.remaining()) {
        add_error(report, finding_code::kMdVersion,
                  "invalid BSJB Version string length");
        return false;
    }
    const u8* version_bytes = sub.current();
    if (version_bytes[version_length - 1u] != 0u) {
        add_error(report, finding_code::kMdVersion,
                  "BSJB Version string is not NUL terminated");
        return false;
    }
    for (u32 i = 0; i + 1u < version_length; ++i) {
        if (version_bytes[i] >= 0x80u) {
            add_error(report, finding_code::kMdVersion,
                      "BSJB Version string contains non-ASCII bytes");
            return false;
        }
    }
    if (!sub.skip(version_length)) {
        add_error(report, finding_code::kMdVersion,
                  "Version string extends past MetaData directory");
        return false;
    }
    const u32 aligned_version = (version_length + 3u) & ~u32(3u);
    if (aligned_version > version_length) {
        const u32 padding = aligned_version - version_length;
        for (u32 i = 0; i < padding; ++i) {
            if (version_bytes[version_length + i] != 0u) {
                add_error(report, finding_code::kMdVersion,
                          "Version string padding must be zero");
                return false;
            }
        }
        if (!sub.skip(padding)) {
            add_error(report, finding_code::kMdVersion,
                      "Version padding extends past MetaData directory");
            return false;
        }
    }

    u16 flags = 0;
    u16 stream_count = 0;
    if (!sub.read_u16(&flags) || !sub.read_u16(&stream_count)) {
        add_error(report, finding_code::kMdStreamHeader,
                  "truncated BSJB Flags/Streams fields");
        return false;
    }
    if (flags != 0u) {
        add_error(report, finding_code::kMdReserved,
                  "BSJB Flags field must be zero");
        return false;
    }
    if (stream_count == 0u || stream_count > 64u) {
        add_error(report, finding_code::kMdStreamHeader,
                  "invalid BSJB stream count");
        return false;
    }

    bool has_tilde = false;
    bool has_minus = false;
    for (u16 index = 0; index < stream_count; ++index) {
        StreamHeader stream;
        if (!sub.read_u32(&stream.offset) || !sub.read_u32(&stream.size)) {
            add_error(report, finding_code::kMdStreamHeader,
                      "truncated stream header Offset/Size");
            return false;
        }
        const std::size_t name_begin = sub.position();
        std::string name;
        bool found_nul = false;
        for (u32 name_byte = 0; name_byte < 32u; ++name_byte) {
            if (sub.remaining() == 0u) {
                break;
            }
            const u8 ch = sub.current()[0];
            if (ch == 0u) {
                found_nul = true;
                break;
            }
            if (ch < 0x20u || ch > 0x7Eu) {
                add_error(report, finding_code::kMdStreamName,
                          "stream name contains non-printable bytes");
                return false;
            }
            name.push_back(static_cast<char>(ch));
            sub.skip(1);
        }
        if (!found_nul) {
            add_error(report, finding_code::kMdStreamName,
                      "stream name missing NUL terminator or longer than 32 "
                      "bytes");
            return false;
        }
        sub.skip(1);  // consume NUL
        const std::size_t name_total = sub.position() - name_begin;
        if (name_total > 32u) {
            add_error(report, finding_code::kMdStreamName,
                      "stream name exceeds 32 bytes including NUL");
            return false;
        }
        const std::size_t padded_name = (name_total + 3u) & ~u32(3u);
        if (!sub.skip(padded_name - name_total)) {
            add_error(report, finding_code::kMdStreamName,
                      "stream name padding extends past MetaData directory");
            return false;
        }
        stream.name = std::move(name);

        if (add_overflow(stream.offset, stream.size)) {
            add_error(report, finding_code::kMdStreamOutOfBounds,
                      "stream range wraps the 64-bit address space: " +
                          stream.name);
            return false;
        }
        if (static_cast<u64>(stream.offset) + stream.size > metadata_size) {
            add_error(report, finding_code::kMdStreamOutOfBounds,
                      "stream extends past MetaData directory: " +
                          stream.name);
            return false;
        }
        stream.file_offset = root_offset + stream.offset;
        md->streams.push_back(std::move(stream));
    }

    for (std::size_t i = 0; i < md->streams.size(); ++i) {
        for (std::size_t j = i + 1; j < md->streams.size(); ++j) {
            if (md->streams[i].name == md->streams[j].name) {
                add_error(report, finding_code::kMdDuplicateStream,
                          "duplicate metadata stream name: " +
                              md->streams[i].name);
                return false;
            }
            const Range range_i{md->streams[i].offset,
                                md->streams[i].size};
            const Range range_j{md->streams[j].offset,
                                md->streams[j].size};
            if (ranges_overlap(range_i, range_j)) {
                add_error(report, finding_code::kMdStreamOverlap,
                          "metadata streams overlap physically: " +
                              md->streams[i].name + " vs " +
                              md->streams[j].name);
                return false;
            }
        }
    }

    for (const StreamHeader& stream : md->streams) {
        if (stream.name == "#~") {
            has_tilde = true;
            md->tables = &stream;
            md->tables_is_minimal = false;
        } else if (stream.name == "#-") {
            has_minus = true;
            md->tables = &stream;
            md->tables_is_minimal = true;
        } else if (stream.name == "#Strings") {
            md->strings = &stream;
        } else if (stream.name == "#Blob") {
            md->blob = &stream;
        } else if (stream.name == "#GUID") {
            md->guid = &stream;
        }
    }
    if (has_tilde && has_minus) {
        add_error(report, finding_code::kMdDualTableStream,
                  "both #~ and #- table streams present (dual-view confusion)");
        return false;
    }
    if (md->tables == nullptr) {
        add_error(report, finding_code::kMdMissingTables,
                  "no #~ or #- metadata table stream present");
        return false;
    }
    if (md->strings == nullptr || md->blob == nullptr) {
        add_error(report, finding_code::kMdMissingTables,
                  "required #Strings/#Blob heap streams are missing");
        return false;
    }

    return true;
}

namespace {

bool check_string_index(ByteReader& reader, const MetadataContext& md,
                        AuditReport* report, const char* table_name,
                        u32 row, u32 index) {
    if (md.strings == nullptr) {
        return true;
    }
    if (index >= md.strings->size) {
        add_error(report, finding_code::kMdStringIndex,
                  std::string(table_name) + " row " + std::to_string(row) +
                      " has #Strings index " + std::to_string(index) +
                      " outside the heap");
        return false;
    }
    const std::size_t begin = md.strings->file_offset + index;
    const std::size_t end = md.strings->file_offset + md.strings->size;
    bool has_nul = false;
    for (std::size_t pos = begin; pos < end; ++pos) {
        if (reader.base()[pos] == 0u) {
            has_nul = true;
            break;
        }
    }
    if (!has_nul) {
        add_error(report, finding_code::kMdStringIndex,
                  std::string(table_name) + " row " + std::to_string(row) +
                      " #Strings string is not NUL terminated");
        return false;
    }
    return true;
}

bool check_guid_index(const MetadataContext& md, AuditReport* report,
                      const char* table_name, u32 row, u32 index) {
    if (index == 0u) {
        return true;  // null GUID reference
    }
    if (md.guid == nullptr) {
        add_error(report, finding_code::kMdGuidIndex,
                  std::string(table_name) + " row " + std::to_string(row) +
                      " references #GUID but the heap is absent");
        return false;
    }
    const u64 slot_end = static_cast<u64>(index) * 16u;
    if (slot_end > md.guid->size) {
        add_error(report, finding_code::kMdGuidIndex,
                  std::string(table_name) + " row " + std::to_string(row) +
                      " has #GUID index " + std::to_string(index) +
                      " outside the heap");
        return false;
    }
    return true;
}

bool check_blob_index(ByteReader& reader, const MetadataContext& md,
                      AuditReport* report, const char* table_name, u32 row,
                      u32 index, std::vector<u8>* blob_out = nullptr) {
    if (index == 0u) {
        if (blob_out != nullptr) {
            blob_out->clear();
        }
        return true;  // null blob reference
    }
    if (md.blob == nullptr || index >= md.blob->size) {
        add_error(report, finding_code::kMdBlobIndex,
                  std::string(table_name) + " row " + std::to_string(row) +
                      " has #Blob index " + std::to_string(index) +
                      " outside the heap");
        return false;
    }
    const std::size_t begin = md.blob->file_offset + index;
    const std::size_t end = md.blob->file_offset + md.blob->size;
    const CompressedResult decoded =
        decode_compressed_uint(reader.base() + begin, end - begin);
    if (!decoded.valid || !decoded.canonical) {
        add_error(report, finding_code::kMdBlobCompressed,
                  std::string(table_name) + " row " + std::to_string(row) +
                      " has malformed/non-canonical ECMA-335 blob length");
        return false;
    }
    const u64 payload_begin =
        static_cast<u64>(begin) + decoded.bytes_consumed;
    const u64 payload_end = payload_begin + decoded.value;
    if (payload_end > end || payload_end < payload_begin) {
        add_error(report, finding_code::kMdBlobCompressed,
                  std::string(table_name) + " row " + std::to_string(row) +
                      " blob payload extends past the #Blob stream end");
        return false;
    }
    if (blob_out != nullptr) {
        blob_out->assign(reader.base() + payload_begin,
                         reader.base() + payload_end);
    }
    return true;
}

}  // namespace

bool audit_tables(ByteReader& reader, const PeContext& pe,
                  MetadataContext* md, AuditReport* report,
                  std::vector<u8>* public_key_blob) {
    (void)pe;
    if (public_key_blob != nullptr) {
        public_key_blob->clear();
    }
    const StreamHeader& tables = *md->tables;
    if (md->tables_is_minimal) {
        add_error(report, finding_code::kMdTablesHeader,
                  "unoptimized #- metadata table stream (EnC) is not accepted "
                  "by the static admission gateway");
        return false;
    }
    if (tables.size < 24u) {
        add_error(report, finding_code::kMdTablesHeader,
                  "metadata tables stream is smaller than its 24-byte header");
        return false;
    }
    if (!reader.seek(tables.file_offset)) {
        add_error(report, finding_code::kMdTablesHeader,
                  "cannot seek to metadata tables stream");
        return false;
    }

    u32 reserved0 = 0;
    u8 major = 0;
    u8 minor = 0;
    u8 heap_sizes = 0;
    u8 reserved1 = 0;
    if (!reader.read_u32(&reserved0)) {
        add_error(report, finding_code::kMdTablesHeader,
                  "truncated #~ header Reserved field");
        return false;
    }
    if (reserved0 != 0u) {
        add_error(report, finding_code::kMdTablesHeader,
                  "#~ header Reserved must be zero");
        return false;
    }
    if (!reader.read_u8(&major) || !reader.read_u8(&minor) ||
        !reader.read_u8(&heap_sizes) || !reader.read_u8(&reserved1)) {
        add_error(report, finding_code::kMdTablesHeader,
                  "truncated #~ version/HeapSizes fields");
        return false;
    }
    if (major != 2u || minor != 0u) {
        add_error(report, finding_code::kMdTablesHeader,
                  "#~ MajorVersion/MinorVersion must be 2.0");
        return false;
    }
    if ((heap_sizes & kHeapSizesReservedMask) != 0u) {
        add_error(report, finding_code::kMdHeapSizes,
                  "HeapSizes reserved high bits are set");
        return false;
    }
    if (reserved1 != 0u) {
        add_error(report, finding_code::kMdReserved,
                  "#~ header trailing Reserved byte must be zero");
        return false;
    }

    md->heap_sizes = heap_sizes;
    md->string_index_size =
        (heap_sizes & kHeapSizesStrings) != 0u ? 4u : 2u;
    md->guid_index_size = (heap_sizes & kHeapSizesGuid) != 0u ? 4u : 2u;
    md->blob_index_size = (heap_sizes & kHeapSizesBlob) != 0u ? 4u : 2u;

    u64 valid = 0;
    u64 sorted = 0;
    if (!reader.read_u64(&valid) || !reader.read_u64(&sorted)) {
        add_error(report, finding_code::kMdTablesHeader,
                  "truncated #~ Valid/Sorted masks");
        return false;
    }
    if ((valid & ~kValidTableMask) != 0u) {
        add_error(report, finding_code::kMdValidMask,
                  "Valid mask references undefined metadata tables");
        return false;
    }
    if ((sorted & ~valid) != 0u) {
        add_error(report, finding_code::kMdSortedMask,
                  "Sorted mask marks tables that are not Valid");
        return false;
    }

    for (u8 table = 0; table < kTableCount; ++table) {
        if ((valid & (u64(1) << table)) == 0u) {
            continue;
        }
        u32 rows = 0;
        if (!reader.read_u32(&rows)) {
            add_error(report, finding_code::kMdTablesHeader,
                      "truncated #~ row count array");
            return false;
        }
        if (rows == 0u) {
            add_error(report, finding_code::kMdTablesHeader,
                      "Valid table " + std::to_string(table) +
                          " declares zero rows");
            return false;
        }
        md->row_counts[table] = rows;
    }

    if (md->row_counts[kTableModule] != 1u) {
        add_error(report, finding_code::kMdModuleRows,
                  "Module table must contain exactly one row");
        return false;
    }
    if (md->row_counts[kTableAssembly] > 1u) {
        add_error(report, finding_code::kMdAssemblyRows,
                  "Assembly table may contain at most one row");
        return false;
    }

    u64 total_row_bytes = 0;
    u64 row_widths[kTableCount] = {};
    for (u8 table = 0; table < kTableCount; ++table) {
        if (md->row_counts[table] == 0u) {
            continue;
        }
        const TableSpec& spec = kTableSpecs[table];
        u64 width = 0;
        for (u8 col = 0; col < spec.column_count; ++col) {
            width += column_width(*md, spec.columns[col]);
        }
        row_widths[table] = width;
        const u64 table_bytes =
            static_cast<u64>(md->row_counts[table]) * width;
        if (table_bytes / width != md->row_counts[table] ||
            add_overflow(total_row_bytes, table_bytes)) {
            add_error(report, finding_code::kMdTableSizeMismatch,
                      "metadata table size computation overflows");
            return false;
        }
        total_row_bytes += table_bytes;
    }

    const u64 available_rows =
        static_cast<u64>(tables.size) - 24u -
        static_cast<u64>(__builtin_popcountll(valid)) * 4u;
    if (total_row_bytes != available_rows) {
        add_error(report, finding_code::kMdTableSizeMismatch,
                  "declared table rows do not exactly fill the #~ stream");
        return false;
    }

    static const char* kTableNames[kTableCount] = {
        "Module", "TypeRef", "TypeDef", "FieldPtr", "Field",
        "MethodPtr", "MethodDef", "ParamPtr", "Param", "InterfaceImpl",
        "MemberRef", "Constant", "CustomAttribute", "FieldMarshal",
        "DeclSecurity", "ClassLayout", "FieldLayout", "StandAloneSig",
        "EventMap", "EventPtr", "Event", "PropertyMap", "PropertyPtr",
        "Property", "MethodSemantics", "MethodImpl", "ModuleRef",
        "TypeSpec", "ImplMap", "FieldRva", "EncLog", "EncMap",
        "Assembly", "AssemblyProcessor", "AssemblyOS",
        "AssemblyRefProcessor", "AssemblyRefOS", "AssemblyRef", "File",
        "ExportedType", "ManifestResource", "NestedClass", "GenericParam",
        "MethodSpec", "GenericParamConstraint"};

    bool heap_ok = true;
    for (u8 table = 0; table < kTableCount; ++table) {
        if (md->row_counts[table] == 0u) {
            continue;
        }
        const TableSpec& spec = kTableSpecs[table];
        for (u32 row = 1; row <= md->row_counts[table]; ++row) {
            for (u8 col = 0; col < spec.column_count; ++col) {
                const ColumnSpec& column = spec.columns[col];
                const std::size_t width = column_width(*md, column);
                u32 value = 0;
                if (!read_index(reader, width, &value)) {
                    add_error(report, finding_code::kMdTableSizeMismatch,
                              "row data extends past the #~ stream");
                    return false;
                }
                switch (column.kind) {
                    case ColumnKind::StringIndex:
                        heap_ok &= check_string_index(
                            reader, *md, report, kTableNames[table], row,
                            value);
                        break;
                    case ColumnKind::GuidIndex:
                        heap_ok &= check_guid_index(
                            *md, report, kTableNames[table], row, value);
                        break;
                    case ColumnKind::BlobIndex: {
                        std::vector<u8> captured;
                        const bool ok = check_blob_index(
                            reader, *md, report, kTableNames[table], row,
                            value,
                            (table == kTableAssembly && col == 6u)
                                ? &captured
                                : nullptr);
                        heap_ok &= ok;
                        if (table == kTableAssembly && col == 6u && ok &&
                            public_key_blob != nullptr) {
                            *public_key_blob = captured;
                        }
                        break;
                    }
                    default:
                        break;
                }
            }
        }
    }

    return heap_ok;
}

}  // namespace detail
}  // namespace dotnet_audit
