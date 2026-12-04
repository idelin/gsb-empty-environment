#include "wim_audit/wim_audit.h"
#include "wim_format.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>
#include <unordered_set>

namespace wim_audit {

namespace {

using format::kChunkTableEntrySize;
using format::kDirEntryFixedSize;
using format::kDirOffAttributes;
using format::kDirOffFileNameLength;
using format::kDirOffLength;
using format::kDirOffSubdirOffset;
using format::kFileAttributeDirectory;
using format::kHeaderSize;
using format::kLookupEntrySize;
using format::kMagic;
using format::kMagicSize;
using format::kOffCbSize;
using format::kOffCompressionSize;
using format::kOffFlags;
using format::kOffImageCount;
using format::kOffPartNumber;
using format::kOffTotalParts;
using format::kOffVersion;
using format::kOffGuid;
using format::kOffMagic;
using format::kOffRhBootMetadata;
using format::kOffRhIntegrity;
using format::kOffRhOffsetTable;
using format::kOffRhXmlData;
using format::kReshdrFlagCompressed;
using format::kReshdrFlagFree;
using format::kReshdrFlagMetadata;
using format::kReshdrOffFlags;
using format::kReshdrOffOffset;
using format::kReshdrOffOriginalSize;
using format::kReshdrShortSize;
using format::kSize56Mask;

std::uint16_t rd16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0]) |
           static_cast<std::uint16_t>(p[1] << 8);
}

std::uint32_t rd32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t rd64(const std::uint8_t* p) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    }
    return value;
}

bool checked_add(std::uint64_t a, std::uint64_t b, std::uint64_t& result) {
    if (a > std::numeric_limits<std::uint64_t>::max() - b) {
        return false;
    }
    result = a + b;
    return true;
}

bool checked_mul(std::uint64_t a, std::uint64_t b, std::uint64_t& result) {
    if (b != 0 && a > std::numeric_limits<std::uint64_t>::max() / b) {
        return false;
    }
    result = a * b;
    return true;
}

// ceil(a / b) with overflow protection; b must be > 0.
bool checked_ceil_div(std::uint64_t a, std::uint64_t b, std::uint64_t& result) {
    if (b == 0) {
        return false;
    }
    if (a == 0) {
        result = 0;
        return true;
    }
    if (a > std::numeric_limits<std::uint64_t>::max() - (b - 1)) {
        return false;
    }
    result = (a + (b - 1)) / b;
    return true;
}

std::string hex64(std::uint64_t value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%llx",
                  static_cast<unsigned long long>(value));
    return buffer;
}

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"':   out += "\\\""; break;
            case '\\':  out += "\\\\"; break;
            case '\b':  out += "\\b"; break;
            case '\f':  out += "\\f"; break;
            case '\n':  out += "\\n"; break;
            case '\r':  out += "\\r"; break;
            case '\t':  out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x",
                                  static_cast<unsigned char>(c));
                    out += buf;
                } else {
                    out.push_back(c);
                }
                break;
        }
    }
    return out;
}

// A validated physical interval participating in overlap analysis.
struct Region {
    std::string owner;
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    std::uint64_t size = 0;
    std::uint64_t offset_field_anchor = 0;
    std::uint64_t index = std::numeric_limits<std::uint64_t>::max();
};

class Auditor {
public:
    Auditor(const std::uint8_t* data, std::size_t size, AuditOptions options)
        : data_(data), size_(size), options_(std::move(options)) {}

    AuditReport run() {
        report_.file_size = static_cast<std::uint64_t>(size_);

        if (data_ == nullptr || size_ < kHeaderSize) {
            emit(Code::HeaderTruncated, Severity::Error,
                 static_cast<std::uint64_t>(size_),
                 "WIM header is fixed at 208 bytes but only " +
                     std::to_string(size_) + " byte(s) are available");
            finalize();
            return std::move(report_);
        }

        parse_header();
        parse_lookup_table();

        if (options_.check_overlaps) {
            check_overlaps();
        }
        if (options_.check_chunks) {
            check_chunks();
        }
        if (options_.check_directories) {
            check_directories();
        }

        finalize();
        return std::move(report_);
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    AuditOptions options_;
    AuditReport report_;
    std::vector<Region> overlap_regions_;
    std::uint64_t directory_records_seen_ = 0;

    void emit(Code code, Severity severity, std::uint64_t offset,
              const std::string& message, std::uint64_t related = 0,
              std::uint64_t record_index = std::numeric_limits<std::uint64_t>::max()) {
        Finding finding;
        finding.code = code;
        finding.severity = severity;
        finding.offset = offset;
        finding.related_offset = related;
        finding.record_index = record_index;
        finding.message = message;
        report_.findings.push_back(std::move(finding));
    }

    void finalize() {
        report_.valid = true;
        for (const Finding& f : report_.findings) {
            if (f.severity == Severity::Error) {
                report_.valid = false;
                break;
            }
        }
    }

    // Read a 24-byte RESHDR_DISK_SHORT at `rec_off` (caller guarantees the
    // bytes are inside the input).
    ReshdrInfo read_reshdr(std::uint64_t rec_off) const {
        const std::uint8_t* p = data_ + rec_off;
        std::uint64_t size_and_flags = rd64(p + format::kReshdrOffSize7);
        ReshdrInfo info;
        info.stored_size = size_and_flags & kSize56Mask;
        info.flags = static_cast<std::uint8_t>(size_and_flags >> 56);
        info.offset = rd64(p + kReshdrOffOffset);
        info.original_size = rd64(p + kReshdrOffOriginalSize);
        info.present = (info.stored_size != 0);
        return info;
    }

    // Validate offset+size arithmetic and file bounds for a descriptor,
    // emitting the precise violation.  On success registers the interval
    // for overlap analysis (unless `register_for_overlap` is false).
    bool declare_region(const ReshdrInfo& info, std::uint64_t record_off,
                        const std::string& owner, std::uint64_t index,
                        bool register_for_overlap) {
        const std::uint64_t size_field_anchor = record_off + format::kReshdrOffSize7;
        const std::uint64_t offset_field_anchor = record_off + kReshdrOffOffset;

        if (!info.present) {
            return true;  // absent descriptor (all-zero)
        }

        std::uint64_t end = 0;
        if (!checked_add(info.offset, info.stored_size, end)) {
            emit(Code::RangeWrap, Severity::Error, offset_field_anchor,
                 "resource '" + owner +
                     "': 64-bit offset " + hex64(info.offset) + " plus 56-bit "
                     "stored size " + hex64(info.stored_size) +
                     " wraps past uint64 (declared end would be "
                     "0x10000000000000000)",
                 0, index);
            return false;
        }

        if (end > static_cast<std::uint64_t>(size_)) {
            emit(Code::RangeTruncated, Severity::Error, size_field_anchor,
                 "resource '" + owner + "': range [" + hex64(info.offset) +
                     ", " + hex64(end) + ") extends beyond end of input (" +
                     std::to_string(size_) + " bytes); stored size field at "
                     "this record declares " + std::to_string(info.stored_size) +
                     " bytes",
                 0, index);
            return false;
        }

        if (register_for_overlap) {
            Region region;
            region.owner = owner;
            region.start = info.offset;
            region.end = end;
            region.size = info.stored_size;
            region.offset_field_anchor = offset_field_anchor;
            region.index = index;
            overlap_regions_.push_back(std::move(region));
        }
        return true;
    }

    void parse_header() {
        HeaderInfo& h = report_.header;

        std::memcpy(h.magic, data_ + kOffMagic, kMagicSize);
        if (std::memcmp(data_ + kOffMagic, kMagic, kMagicSize) != 0) {
            char actual[32];
            std::snprintf(actual, sizeof(actual),
                          "%02x %02x %02x %02x %02x %02x %02x %02x",
                          data_[0], data_[1], data_[2], data_[3],
                          data_[4], data_[5], data_[6], data_[7]);
            emit(Code::BadMagic, Severity::Error, kOffMagic,
                 "invalid WIM magic at offset 0: expected 'MSWIM\\0\\0\\0' "
                 "(4D 53 57 49 4D 00 00 00), found " + std::string(actual));
        }

        h.header_size = rd32(data_ + kOffCbSize);
        if (h.header_size != kHeaderSize) {
            emit(Code::BadHeaderSize, Severity::Error, kOffCbSize,
                 "WIMHeader cbSize at 0x08 is " + std::to_string(h.header_size) +
                     " but the fixed WIM header is " + std::to_string(kHeaderSize) +
                     " bytes");
        }

        h.version = rd32(data_ + kOffVersion);
        h.flags = rd32(data_ + kOffFlags);
        h.chunk_size = rd32(data_ + kOffCompressionSize);
        std::memcpy(h.guid, data_ + kOffGuid, 16);
        h.part_number = rd16(data_ + kOffPartNumber);
        h.total_parts = rd16(data_ + kOffTotalParts);
        h.image_count = rd32(data_ + kOffImageCount);

        if (h.chunk_size != 0) {
            const bool power_of_two =
                (h.chunk_size & (h.chunk_size - 1)) == 0;
            if (!power_of_two || h.chunk_size > options_.max_chunk_size) {
                emit(Code::BadChunkSize, Severity::Error, kOffCompressionSize,
                     "dwCompressionSize at 0x14 is " + std::to_string(h.chunk_size) +
                         " which is not a supported power-of-two chunk size "
                         "(policy ceiling " +
                         std::to_string(options_.max_chunk_size) + ")");
            }
        }

        // The 208-byte header itself is a physical region that no resource
        // descriptor may alias.
        Region header_region;
        header_region.owner = "WIMHeader[0,208)";
        header_region.start = 0;
        header_region.end = kHeaderSize;
        header_region.size = kHeaderSize;
        header_region.offset_field_anchor = 0;
        overlap_regions_.push_back(header_region);

        struct DescSlot {
            std::size_t off;
            const char* name;
            ReshdrInfo HeaderInfo::*member;
        };
        const DescSlot slots[] = {
            {kOffRhOffsetTable, "rhOffsetTable", &HeaderInfo::rh_offset_table},
            {kOffRhXmlData, "rhXmlData", &HeaderInfo::rh_xml_data},
            {kOffRhBootMetadata, "rhBootMetadata", &HeaderInfo::rh_boot_metadata},
            {kOffRhIntegrity, "rhIntegrity", &HeaderInfo::rh_integrity},
        };
        for (std::size_t slot = 0; slot < 4; ++slot) {
            const DescSlot& s = slots[slot];
            ReshdrInfo info = read_reshdr(static_cast<std::uint64_t>(s.off));
            h.*(s.member) = info;
            declare_region(info, static_cast<std::uint64_t>(s.off),
                           std::string("header:") + s.name,
                           std::numeric_limits<std::uint64_t>::max(), true);
        }
    }

    void parse_lookup_table() {
        const ReshdrInfo& table = report_.header.rh_offset_table;
        if (!table.present) {
            emit(Code::LookupTableMissing, Severity::Error, kOffRhOffsetTable,
                 "header rhOffsetTable descriptor at 0x30 is empty; no lookup "
                 "table can be audited");
            return;
        }

        const std::uint64_t table_record_off = kOffRhOffsetTable;
        if ((table.flags & kReshdrFlagCompressed) != 0) {
            emit(Code::LookupTableCompressed, Severity::Error,
                 table_record_off + kReshdrOffFlags,
                 "rhOffsetTable resource carries RESHDR_FLAG_COMPRESSED; the "
                 "pre-parse static auditor parses the lookup table as raw "
                 "50-byte RESHDR_DISK records");
            return;
        }

        const std::uint64_t table_off = table.offset;
        const std::uint64_t table_len = table.stored_size;

        std::uint64_t table_end = 0;
        if (!checked_add(table_off, table_len, table_end) ||
            table_end > static_cast<std::uint64_t>(size_)) {
            // RangeWrap / RangeTruncated for rhOffsetTable was emitted while
            // validating the header descriptors.
            return;
        }

        if (table_len < kLookupEntrySize ||
            (table_len % kLookupEntrySize) != 0) {
            emit(Code::LookupTableSize, Severity::Error,
                 table_record_off + format::kReshdrOffSize7,
                 "rhOffsetTable stored size " + std::to_string(table_len) +
                     " is not a whole number of " +
                     std::to_string(kLookupEntrySize) +
                     "-byte RESHDR_DISK records (remainder " +
                     std::to_string(table_len % kLookupEntrySize) + ")");
        }

        const std::uint64_t count = table_len / kLookupEntrySize;
        for (std::uint64_t i = 0; i < count; ++i) {
            const std::uint64_t rec_off = table_off + i * kLookupEntrySize;
            if (rec_off + kLookupEntrySize > static_cast<std::uint64_t>(size_)) {
                emit(Code::LookupEntryTruncated, Severity::Error, rec_off,
                     "lookup entry #" + std::to_string(i) +
                     " at file offset " + hex64(rec_off) +
                     " is truncated");
                break;
            }

            ReshdrInfo info = read_reshdr(rec_off);
            ResourceInfo res;
            res.lookup_index = static_cast<std::uint32_t>(i);
            res.record_file_offset = rec_off;
            res.offset = info.offset;
            res.stored_size = info.stored_size;
            res.original_size = info.original_size;
            res.flags = info.flags;
            res.part_number = rd16(data_ + rec_off + format::kLookupOffPartNumber);
            res.ref_count = rd32(data_ + rec_off + format::kLookupOffRefCount);
            res.free_entry = (info.flags & kReshdrFlagFree) != 0;
            res.is_metadata = (info.flags & kReshdrFlagMetadata) != 0;
            res.compressed = (info.flags & kReshdrFlagCompressed) != 0;
            report_.resources.push_back(res);

            // Free entries are still arithmetic/bounds checked (they are
            // reachable bytes), but stale free records do not participate
            // in live-region alias analysis.
            declare_region(info, rec_off, "lookup[" + std::to_string(i) + "]", i,
                           !res.free_entry);
        }
    }

    // Sweep-line overlap/alias detection.  Regions are sorted by start
    // (stable so declaration order breaks equal starts); a region whose
    // start is before the maximum previous end overlaps that previous
    // interval, and the finding is anchored at the current record's
    // Offset field -- the precise declaration under audit.
    void check_overlaps() {
        std::vector<Region> regions = overlap_regions_;
        std::stable_sort(regions.begin(), regions.end(),
                         [](const Region& a, const Region& b) {
                             return a.start < b.start;
                         });

        std::uint64_t max_end = 0;
        const Region* max_owner = nullptr;
        for (const Region& r : regions) {
            if (max_owner != nullptr && r.start < max_end) {
                emit(Code::RegionOverlap, Severity::Error,
                     r.offset_field_anchor,
                     "physical offset alias conflict: '" + r.owner +
                         "' declares [" + hex64(r.start) + ", " + hex64(r.end) +
                         ") which overlaps already-declared '" +
                         max_owner->owner + "' [" + hex64(max_owner->start) +
                         ", " + hex64(max_owner->end) + ")",
                     max_owner->offset_field_anchor, r.index);
            }
            if (r.end > max_end) {
                max_end = r.end;
                max_owner = &r;
            }
        }
    }

    void check_chunks() {
        const std::uint32_t chunk_size = report_.header.chunk_size;

        for (const ResourceInfo& res : report_.resources) {
            if (!res.compressed) {
                continue;
            }

            const std::uint64_t phys = res.offset;
            const std::uint64_t stored = res.stored_size;
            const std::uint64_t original = res.original_size;
            const std::uint64_t orig_field_anchor =
                res.record_file_offset + kReshdrOffOriginalSize;

            // Skip payload geometry for ranges that already failed
            // overflow/bounds validation (the precise finding is emitted).
            std::uint64_t resource_end = 0;
            if (!checked_add(phys, stored, resource_end) ||
                resource_end > report_.file_size) {
                continue;
            }

            // --- Decompression bomb policy (declared expansion) ----------
            bool bomb = false;
            std::string bomb_reason;
            if (original > options_.max_uncompressed_bytes) {
                bomb = true;
                bomb_reason = "declared uncompressed size " + hex64(original) +
                              " exceeds policy cap " +
                              std::to_string(options_.max_uncompressed_bytes);
            }
            const std::uint64_t ratio = (stored != 0) ? original / stored : original;
            if (options_.max_expansion_ratio != 0 &&
                ratio > options_.max_expansion_ratio) {
                bomb = true;
                bomb_reason += (bomb_reason.empty() ? "" : "; ");
                bomb_reason = "expansion ratio " + std::to_string(ratio) +
                              ":1 (" + std::to_string(original) + " uncompressed vs " +
                              std::to_string(stored) + " stored) exceeds limit " +
                              std::to_string(options_.max_expansion_ratio);
            }
            if (bomb) {
                emit(Code::DecompressionBomb, Severity::Error,
                     orig_field_anchor,
                     "possible decompression bomb in lookup[" +
                         std::to_string(res.lookup_index) + "]: " + bomb_reason,
                     0, res.lookup_index);
            }

            if (chunk_size == 0) {
                // BadChunkSize was already emitted for the header field.
                continue;
            }

            // --- Chunk table geometry ------------------------------------
            std::uint64_t chunk_count = 0;
            if (!checked_ceil_div(original, static_cast<std::uint64_t>(chunk_size),
                                  chunk_count)) {
                emit(Code::ChunkTableTruncated, Severity::Error, phys,
                     "lookup[" + std::to_string(res.lookup_index) +
                     "]: cannot derive chunk count from original size " +
                     hex64(original) + " and chunk size " +
                     std::to_string(chunk_size),
                     orig_field_anchor, res.lookup_index);
                continue;
            }

            std::uint64_t table_bytes = 0;
            if (!checked_mul(chunk_count, kChunkTableEntrySize, table_bytes)) {
                emit(Code::ChunkTableTruncated, Severity::Error, phys,
                     "lookup[" + std::to_string(res.lookup_index) +
                     "]: chunk table byte count overflows for " +
                     std::to_string(chunk_count) + " chunks",
                     orig_field_anchor, res.lookup_index);
                continue;
            }

            const bool table_fully_present = (table_bytes <= stored);
            if (!table_fully_present) {
                emit(Code::ChunkTableTruncated, Severity::Error, phys,
                     "lookup[" + std::to_string(res.lookup_index) +
                     "]: chunk table for " + std::to_string(chunk_count) +
                     " chunks needs " + std::to_string(table_bytes) +
                     " bytes but the resource stores only " +
                     std::to_string(stored) + " bytes",
                     orig_field_anchor, res.lookup_index);
            }

            // Validate every u32 offset that is physically present.  When
            // the table is truncated this still scans the available prefix
            // and reports regression/out-of-range values in it.
            const std::uint64_t available =
                std::min(chunk_count, stored / kChunkTableEntrySize);
            std::vector<std::uint32_t> offsets(
                static_cast<std::size_t>(available));
            for (std::uint64_t j = 0; j < available; ++j) {
                const std::uint64_t field_off = phys + j * kChunkTableEntrySize;
                offsets[static_cast<std::size_t>(j)] = rd32(data_ + field_off);
            }

            for (std::uint64_t j = 0; j < available; ++j) {
                const std::uint64_t field_off = phys + j * kChunkTableEntrySize;
                const std::uint64_t value = offsets[static_cast<std::size_t>(j)];

                if (value > stored) {
                    emit(Code::ChunkOffsetOutOfRange, Severity::Error, field_off,
                         "lookup[" + std::to_string(res.lookup_index) +
                         "] chunk table entry[" + std::to_string(j) +
                         "] offset " + hex64(value) + " is outside the resource "
                         "(stored size " + std::to_string(stored) + ")",
                         phys, res.lookup_index);
                    continue;
                }

                if (j == 0 && table_fully_present && value < table_bytes) {
                    emit(Code::ChunkOffsetOutOfRange, Severity::Error, field_off,
                         "lookup[" + std::to_string(res.lookup_index) +
                         "] first chunk offset " + hex64(value) +
                         " points inside the " + std::to_string(table_bytes) +
                         "-byte chunk table (chunks must start after it)",
                         phys, res.lookup_index);
                    continue;
                }

                if (j > 0 && value < offsets[static_cast<std::size_t>(j - 1)]) {
                    const std::uint64_t prev_field =
                        phys + (j - 1) * kChunkTableEntrySize;
                    emit(Code::ChunkOffsetRegression, Severity::Error, field_off,
                         "lookup[" + std::to_string(res.lookup_index) +
                         "] chunk offset regression at entry[" +
                         std::to_string(j) + "]: " + hex64(value) +
                         " < previous entry[" + std::to_string(j - 1) + "] " +
                         hex64(offsets[static_cast<std::size_t>(j - 1)]),
                         prev_field, res.lookup_index);
                }
            }
        }
    }

    void check_directories() {
        for (const ResourceInfo& res : report_.resources) {
            if (!res.is_metadata || res.compressed) {
                // Compressed metadata would require a codec decode before
                // DIRENTRY inspection; the chunk/bomb checks above still
                // cover it.  This pre-parse auditor walks raw necklaces.
                continue;
            }
            std::uint64_t section_end = 0;
            if (!checked_add(res.offset, res.stored_size, section_end) ||
                section_end > report_.file_size) {
                continue;  // range/wrap/truncation already reported
            }

            const std::uint64_t base = res.offset;
            const std::uint64_t section_size = res.stored_size;

            if (section_size < kDirEntryFixedSize) {
                emit(Code::DirectoryEntryTruncated, Severity::Error, base,
                     "metadata section for lookup[" +
                         std::to_string(res.lookup_index) + "] is only " +
                         std::to_string(section_size) +
                         " bytes; a DIRENTRY fixed header is " +
                         std::to_string(kDirEntryFixedSize) + " bytes",
                     0, res.lookup_index);
                continue;
            }

            // Offset 0 is the image root DIRENTRY; its liSubdirOffset points
            // at the root child necklace.
            const std::uint64_t root_len = rd64(data_ + base + kDirOffLength);
            if (root_len < kDirEntryFixedSize || root_len > section_size) {
                emit(Code::DirectoryEntryLength, Severity::Error,
                     base + kDirOffLength,
                     "metadata root DIRENTRY at section offset 0 has invalid "
                     "liLength " + std::to_string(root_len),
                     0, res.lookup_index);
                continue;
            }
            check_name_bounds(res.lookup_index, base, 0, root_len);

            const std::uint64_t root_sub =
                rd64(data_ + base + kDirOffSubdirOffset);
            std::unordered_set<std::uint64_t> active;
            std::unordered_set<std::uint64_t> done;
            walk_necklace(res.lookup_index, base, section_size, root_sub,
                          base + kDirOffSubdirOffset, 1, active, done);
            ++report_.directory_sections_parsed;
        }
    }

    void check_name_bounds(std::uint32_t meta_index, std::uint64_t base,
                           std::uint64_t rec_sec_off, std::uint64_t rec_len) {
        const std::uint16_t name_len =
            rd16(data_ + base + rec_sec_off + kDirOffFileNameLength);
        const std::uint64_t name_end =
            static_cast<std::uint64_t>(format::kDirOffFileName) + name_len;
        if (name_end > rec_len) {
            emit(Code::DirectoryNameOverrun, Severity::Error,
                 base + rec_sec_off + kDirOffFileNameLength,
                 "DIRENTRY at metadata section offset " + hex64(rec_sec_off) +
                 " declares wFileNameLength=" + std::to_string(name_len) +
                 " but the record liLength=" + std::to_string(rec_len) +
                 " cannot contain the name",
                 0, meta_index);
        }
    }

    // Walk one sibling necklace starting at `start` (section-relative).
    // `caller_anchor` is the file offset of the liSubdirOffset field that
    // referenced this necklace (where a cycle/OOB is anchored).
    bool walk_necklace(std::uint32_t meta_index, std::uint64_t base,
                       std::uint64_t section_size, std::uint64_t start,
                       std::uint64_t caller_anchor, std::uint32_t depth,
                       std::unordered_set<std::uint64_t>& active,
                       std::unordered_set<std::uint64_t>& done) {
        if (depth > options_.max_directory_depth) {
            emit(Code::DirectoryWalkLimit, Severity::Error, caller_anchor,
                 "directory nesting depth exceeds policy limit " +
                     std::to_string(options_.max_directory_depth),
                 start, meta_index);
            return false;
        }

        if (start >= section_size || section_size - start < sizeof(std::uint64_t)) {
            emit(Code::DirectorySubdirOutOfBounds, Severity::Error,
                 caller_anchor,
                 "liSubdirOffset " + hex64(start) +
                 " points outside the metadata section (size " +
                 std::to_string(section_size) + " bytes)",
                 start, meta_index);
            return false;
        }

        if (active.find(start) != active.end()) {
            emit(Code::DirectoryCycle, Severity::Error, caller_anchor,
                 "liSubdirOffset targets necklace at section offset " +
                     hex64(start) + " which is already on the active directory "
                     "path; liSubdirOffset forms a directory loop",
                 start, meta_index);
            return false;
        }
        if (done.find(start) != done.end()) {
            emit(Code::DirectoryAlias, Severity::Error, caller_anchor,
                 "liSubdirOffset targets necklace at section offset " +
                     hex64(start) + " which was already linked by another "
                     "directory (shared child alias)",
                 start, meta_index);
            return false;
        }

        active.insert(start);
        std::uint64_t cur = start;
        bool healthy = true;

        while (true) {
            if (directory_records_seen_++ >= options_.max_directory_records) {
                emit(Code::DirectoryWalkLimit, Severity::Error,
                     base + cur + kDirOffLength,
                     "DIRENTRY walk record count exceeds policy limit " +
                         std::to_string(options_.max_directory_records),
                     start, meta_index);
                healthy = false;
                break;
            }

            // Only the 8-byte liLength field is needed to recognize a
            // necklace terminator (liLength == 0); a terminator is exactly
            // one zero u64 and must not be rejected as a truncated header.
            if (section_size - cur < sizeof(std::uint64_t)) {
                emit(Code::DirectoryEntryTruncated, Severity::Error,
                     base + cur,
                     "DIRENTRY liLength at metadata section offset " + hex64(cur) +
                     " is truncated: only " +
                     std::to_string(section_size - cur) +
                     " byte(s) remain for the 8-byte length field",
                     start, meta_index);
                healthy = false;
                break;
            }

            const std::uint64_t rec_len =
                rd64(data_ + base + cur + kDirOffLength);
            if (rec_len == 0) {
                break;  // necklace terminator
            }
            if (rec_len < kDirEntryFixedSize || cur + rec_len > section_size) {
                emit(Code::DirectoryEntryLength, Severity::Error,
                     base + cur + kDirOffLength,
                     "DIRENTRY at metadata section offset " + hex64(cur) +
                     " has invalid liLength " + std::to_string(rec_len) +
                     " (fixed header " + std::to_string(kDirEntryFixedSize) +
                     ", section size " + std::to_string(section_size) + ")",
                     0, meta_index);
                healthy = false;
                break;
            }

            check_name_bounds(meta_index, base, cur, rec_len);

            const std::uint32_t attributes =
                rd32(data_ + base + cur + kDirOffAttributes);
            const std::uint64_t subdir =
                rd64(data_ + base + cur + kDirOffSubdirOffset);

            if ((attributes & kFileAttributeDirectory) != 0) {
                walk_necklace(meta_index, base, section_size, subdir,
                              base + cur + kDirOffSubdirOffset, depth + 1,
                              active, done);
            }

            cur += rec_len;
        }

        active.erase(start);
        done.insert(start);
        return healthy;
    }
};

}  // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

AuditReport audit_buffer(const std::uint8_t* data, std::size_t size,
                         const AuditOptions& options) {
    Auditor auditor(data, size, options);
    return auditor.run();
}

AuditReport audit_bytes(const std::vector<std::uint8_t>& image,
                       const AuditOptions& options) {
    return audit_buffer(image.data(), image.size(), options);
}

AuditReport audit_file(const std::string& path, const AuditOptions& options) {
    AuditReport report;
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        report.file_size = 0;
        report.findings.push_back(
            Finding{Code::IoReadFailed, Severity::Error, 0, 0, 0,
                    "cannot open image file for auditing: " + path});
        report.valid = false;
        return report;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff length = file.tellg();
    if (length < 0) {
        report.findings.push_back(
            Finding{Code::IoReadFailed, Severity::Error, 0, 0, 0,
                    "cannot determine size of image file: " + path});
        report.valid = false;
        return report;
    }
    file.seekg(0, std::ios::beg);

    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(length));
    if (length > 0) {
        file.read(reinterpret_cast<char*>(buffer.data()), length);
        if (!file) {
            report.findings.push_back(
                Finding{Code::IoReadFailed, Severity::Error,
                        static_cast<std::uint64_t>(length), 0, 0,
                        "short read while loading image file: " + path});
            report.valid = false;
            return report;
        }
    }
    return audit_bytes(buffer, options);
}

bool AuditReport::has(Code code) const {
    return find(code) != nullptr;
}

const Finding* AuditReport::find(Code code) const {
    for (const Finding& f : findings) {
        if (f.code == code) {
            return &f;
        }
    }
    return nullptr;
}

std::size_t AuditReport::count(Code code) const {
    std::size_t n = 0;
    for (const Finding& f : findings) {
        if (f.code == code) {
            ++n;
        }
    }
    return n;
}

const char* code_to_string(Code code) {
    switch (code) {
        case Code::None: return "None";
        case Code::IoReadFailed: return "IoReadFailed";
        case Code::HeaderTruncated: return "HeaderTruncated";
        case Code::BadMagic: return "BadMagic";
        case Code::BadHeaderSize: return "BadHeaderSize";
        case Code::BadChunkSize: return "BadChunkSize";
        case Code::LookupTableMissing: return "LookupTableMissing";
        case Code::LookupTableSize: return "LookupTableSize";
        case Code::LookupTableCompressed: return "LookupTableCompressed";
        case Code::LookupEntryTruncated: return "LookupEntryTruncated";
        case Code::RangeWrap: return "RangeWrap";
        case Code::RangeTruncated: return "RangeTruncated";
        case Code::RegionOverlap: return "RegionOverlap";
        case Code::ChunkTableTruncated: return "ChunkTableTruncated";
        case Code::ChunkOffsetRegression: return "ChunkOffsetRegression";
        case Code::ChunkOffsetOutOfRange: return "ChunkOffsetOutOfRange";
        case Code::DecompressionBomb: return "DecompressionBomb";
        case Code::DirectoryEntryTruncated: return "DirectoryEntryTruncated";
        case Code::DirectoryEntryLength: return "DirectoryEntryLength";
        case Code::DirectoryNameOverrun: return "DirectoryNameOverrun";
        case Code::DirectorySubdirOutOfBounds: return "DirectorySubdirOutOfBounds";
        case Code::DirectoryCycle: return "DirectoryCycle";
        case Code::DirectoryAlias: return "DirectoryAlias";
        case Code::DirectoryWalkLimit: return "DirectoryWalkLimit";
        case Code::AuditInternal: return "AuditInternal";
    }
    return "UnknownCode";
}

const char* severity_to_string(Severity severity) {
    switch (severity) {
        case Severity::Error: return "error";
        case Severity::Warning: return "warning";
        case Severity::Info: return "info";
    }
    return "unknown";
}

std::string format_offset(std::uint64_t offset) {
    return hex64(offset);
}

std::string AuditReport::to_text() const {
    std::ostringstream out;
    std::size_t errors = 0, warnings = 0, infos = 0;
    for (const Finding& f : findings) {
        if (f.severity == Severity::Error) ++errors;
        else if (f.severity == Severity::Warning) ++warnings;
        else ++infos;
    }

    out << "WIM pre-parse audit report\n";
    out << "  input size : " << file_size << " bytes\n";
    out << "  status     : " << (valid ? "SAFE (no error findings)"
                                       : "UNSAFE (" + std::to_string(errors) +
                                             " error(s)" +
                                             (warnings ? ", " + std::to_string(warnings) +
                                                            " warning(s)"
                                                      : "") +
                                             (infos ? ", " + std::to_string(infos) + " info"
                                                      : "") + ")")
        << "\n";

    const HeaderInfo& h = header;
    out << "  header     : magic=";
    for (std::size_t i = 0; i < 8; ++i) {
        char buf[4];
        std::snprintf(buf, sizeof(buf), "%02x", h.magic[i]);
        out << buf;
    }
    out << " cbSize=" << h.header_size << " version=" << hex64(h.version)
        << " flags=" << hex64(h.flags) << " chunkSize=" << h.chunk_size
        << " images=" << h.image_count
        << " parts=" << h.part_number << "/" << h.total_parts << "\n";

    struct DescLine {
        const char* name;
        const ReshdrInfo* r;
    };
    const DescLine descs[] = {
        {"rhOffsetTable", &h.rh_offset_table},
        {"rhXmlData", &h.rh_xml_data},
        {"rhBootMetadata", &h.rh_boot_metadata},
        {"rhIntegrity", &h.rh_integrity},
    };
    for (const DescLine& d : descs) {
        out << "  descriptor " << d.name << " : ";
        if (!d.r->present) {
            out << "<absent>\n";
        } else {
            out << "offset=" << hex64(d.r->offset)
                << " stored=" << d.r->stored_size
                << " original=" << d.r->original_size
                << " flags=0x" << std::hex << static_cast<unsigned>(d.r->flags)
                << std::dec << "\n";
        }
    }

    out << "  lookup entries: " << resources.size()
        << " (metadata sections walked: " << directory_sections_parsed << ")\n";
    for (const ResourceInfo& r : resources) {
        out << "    #" << r.lookup_index << " record@" << hex64(r.record_file_offset)
            << " phys=" << hex64(r.offset) << " stored=" << r.stored_size
            << " orig=" << r.original_size << " flags=0x" << std::hex
            << static_cast<unsigned>(r.flags) << std::dec;
        if (r.free_entry) out << " FREE";
        if (r.is_metadata) out << " METADATA";
        if (r.compressed) out << " COMPRESSED";
        out << "\n";
    }

    if (!findings.empty()) {
        out << "  findings (" << findings.size() << "):\n";
        for (const Finding& f : findings) {
            out << "    [" << severity_to_string(f.severity) << "] "
                << code_to_string(f.code) << " (code="
                << static_cast<std::uint32_t>(f.code) << ") at offset "
                << format_offset(f.offset) << " (" << f.offset << ")"
                ;
            if (f.record_index != std::numeric_limits<std::uint64_t>::max()) {
                out << " record=" << f.record_index;
            }
            if (f.related_offset != 0) {
                out << " related=" << format_offset(f.related_offset);
            }
            out << "\n      " << f.message << "\n";
        }
    }
    return out.str();
}

std::string AuditReport::to_json() const {
    std::ostringstream out;
    out << "{\n  \"valid\": " << (valid ? "true" : "false")
        << ",\n  \"file_size\": " << file_size << ",\n";
    out << "  \"header\": {\n";
    out << "    \"header_size\": " << header.header_size << ",\n";
    out << "    \"version\": " << header.version << ",\n";
    out << "    \"flags\": " << header.flags << ",\n";
    out << "    \"chunk_size\": " << header.chunk_size << ",\n";
    out << "    \"image_count\": " << header.image_count << ",\n";
    out << "    \"part_number\": " << header.part_number << ",\n";
    out << "    \"total_parts\": " << header.total_parts << "\n";
    out << "  },\n";
    out << "  \"resources\": [\n";
    for (std::size_t i = 0; i < resources.size(); ++i) {
        const ResourceInfo& r = resources[i];
        out << "    {\"index\": " << r.lookup_index
            << ", \"record_offset\": " << r.record_file_offset
            << ", \"offset\": " << r.offset
            << ", \"stored_size\": " << r.stored_size
            << ", \"original_size\": " << r.original_size
            << ", \"flags\": " << static_cast<unsigned>(r.flags)
            << ", \"free\": " << (r.free_entry ? "true" : "false")
            << ", \"metadata\": " << (r.is_metadata ? "true" : "false")
            << ", \"compressed\": " << (r.compressed ? "true" : "false") << "}";
        out << (i + 1 == resources.size() ? "\n" : ",\n");
    }
    out << "  ],\n";
    out << "  \"findings\": [\n";
    for (std::size_t i = 0; i < findings.size(); ++i) {
        const Finding& f = findings[i];
        out << "    {\"code\": \"" << code_to_string(f.code)
            << "\", \"code_value\": " << static_cast<std::uint32_t>(f.code)
            << ", \"severity\": \"" << severity_to_string(f.severity)
            << "\", \"offset\": " << f.offset
            << ", \"offset_hex\": \"" << format_offset(f.offset)
            << "\", \"related_offset\": " << f.related_offset
            << ", \"record_index\": "
            << (f.record_index == std::numeric_limits<std::uint64_t>::max()
                    ? std::string("null")
                    : std::to_string(f.record_index))
            << ", \"message\": \"" << json_escape(f.message) << "\"}";
        out << (i + 1 == findings.size() ? "\n" : ",\n");
    }
    out << "  ]\n}\n";
    return out.str();
}

}  // namespace wim_audit
