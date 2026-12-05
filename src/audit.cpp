#include "udif_guard/udif_guard.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <sstream>

#include "codec.hpp"

namespace udif_guard {

namespace {

void add_finding(std::vector<Finding>& findings, FindingCode code,
                 Severity severity, std::string message,
                 std::uint64_t table_index = kInvalidIndex,
                 std::uint64_t chunk_index = kInvalidIndex,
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

bool intervals_overlap(std::uint64_t start_a, std::uint64_t end_a,
                       std::uint64_t start_b, std::uint64_t end_b) {
    // Half-open intervals [start, end): adjacency is not overlap.
    return start_a < end_b && start_b < end_a;
}

struct SectorRef {
    std::uint64_t start;
    std::uint64_t end;
    std::uint64_t table_index;
    std::uint64_t chunk_index;
};

struct PhysicalRef {
    std::uint64_t start;
    std::uint64_t end;
    std::uint64_t table_index;
    std::uint64_t chunk_index;
};

struct ForkRange {
    bool overflow = false;
    bool within_trailer = false;
    bool usable = false;
    std::uint64_t end = 0;
};

ForkRange validate_fork_range(const KolyTrailer& koly, const char* label,
                              std::uint64_t offset, std::uint64_t length,
                              std::vector<Finding>& findings) {
    ForkRange range;
    std::uint64_t end = 0;
    if (!codec::add_u64(offset, length, &end)) {
        range.overflow = true;
        add_finding(findings, FindingCode::RangeAddOverflow, Severity::Error,
                    std::string(label) +
                        " interval offset+length overflows uint64: offset=" +
                        std::to_string(offset) + " length=" +
                        std::to_string(length));
        return range;
    }
    range.end = end;
    if (end > koly.trailer_offset) {
        add_finding(findings, FindingCode::RangeBeyondTrailer,
                    Severity::Error,
                    std::string(label) + " interval [" +
                        std::to_string(offset) + ", " +
                        std::to_string(end) + ") ends at " +
                        std::to_string(end) +
                        " but koly trailer starts at " +
                        std::to_string(koly.trailer_offset) +
                        " (range crosses the trailer start)");
        return range;
    }
    range.within_trailer = true;
    range.usable = true;
    return range;
}

}  // namespace

AuditReport audit_image(const std::uint8_t* data, std::size_t size,
                        const AuditOptions& options) {
    AuditReport report;
    report.image_size = size;

    if (data == nullptr && size != 0) {
        add_finding(report.findings, FindingCode::NullImageBuffer,
                    Severity::Error, "audit_image received a null data pointer");
        report.safe = false;
        return report;
    }

    if (size < kKolyTrailerSize) {
        add_finding(report.findings, FindingCode::ImageTooSmall,
                    Severity::Error,
                    "image is only " + std::to_string(size) +
                        " byte(s); a 512-byte koly trailer is required");
        report.safe = false;
        return report;
    }

    report.koly = read_koly_trailer(data, size);
    report.trailer_parsed = true;
    const KolyTrailer& koly = report.koly;
    const std::uint8_t* trailer_bytes = data + koly.trailer_offset;

    const std::uint32_t magic = codec::be32(trailer_bytes);
    if (magic != kKolyMagic) {
        add_finding(report.findings, FindingCode::KolyBadMagic,
                    Severity::Error,
                    "koly magic mismatch at offset " +
                        std::to_string(koly.trailer_offset) +
                        ": expected 0x6b6f6c79 ('koly'), got 0x" +
                        [&] {
                            static const char* digits = "0123456789abcdef";
                            std::string hex;
                            for (int i = 7; i >= 0; --i) {
                                hex.push_back(
                                    digits[(magic >> (4 * i)) & 0xFu]);
                            }
                            return hex;
                        }());
        report.safe = false;
        return report;
    }

    if (koly.version != kKolyVersion) {
        add_finding(report.findings, FindingCode::KolyBadVersion,
                    Severity::Error,
                    "koly version is " + std::to_string(koly.version) +
                        "; required version 4");
        report.safe = false;
        return report;
    }

    if (koly.header_size != kKolyTrailerSize) {
        add_finding(report.findings, FindingCode::KolyBadHeaderSize,
                    Severity::Error,
                    "koly header_size field is " +
                        std::to_string(koly.header_size) +
                        "; expected 512");
    }

    // ---- Fork range validation (overflow, trailer boundary, overlap) ----
    ForkRange data_fork = validate_fork_range(
        koly, "DataFork", koly.data_fork_offset, koly.data_fork_length,
        report.findings);
    ForkRange xml_range = validate_fork_range(
        koly, "XmlMetadata", koly.xml_offset, koly.xml_length,
        report.findings);

    if (xml_range.usable && koly.xml_length == 0) {
        xml_range.usable = false;
        add_finding(report.findings, FindingCode::XmlRangeEmpty,
                    Severity::Error,
                    "XmlOffset/XmlLength describe an empty metadata range");
    }

    if (data_fork.usable && xml_range.usable) {
        const bool overlaps =
            koly.data_fork_offset < xml_range.end &&
            koly.xml_offset < data_fork.end;
        if (overlaps) {
            add_finding(report.findings, FindingCode::ForksOverlap,
                        Severity::Error,
                        "DataFork [" +
                            std::to_string(koly.data_fork_offset) + ", " +
                            std::to_string(data_fork.end) +
                            ") overlaps XmlMetadata [" +
                            std::to_string(koly.xml_offset) + ", " +
                            std::to_string(xml_range.end) + ")");
        }
    }

    // ---- Extract blkx/mish tables from the XML metadata ----
    if (xml_range.usable) {
        const std::uint8_t* xml_bytes = data + koly.xml_offset;
        report.tables = extract_mish_tables(
            xml_bytes, static_cast<std::size_t>(koly.xml_length),
            report.findings, options.strict_unknown_types);
    }
    report.audit_completed = true;

    // ---- Resolve the global koly.SectorCount bound ----
    std::uint64_t sector_bound = 0;
    const char* bound_source = "none";
    bool bound_valid = false;
    if (options.sector_count_override != 0) {
        sector_bound = options.sector_count_override;
        bound_source = "options";
        bound_valid = true;
    } else if (koly.sector_count != 0) {
        sector_bound = koly.sector_count;
        bound_source = "koly";
        bound_valid = true;
    } else {
        std::uint64_t derived = 0;
        bool derived_overflow = false;
        for (const MishTable& table : report.tables) {
            std::uint64_t table_end = 0;
            if (!codec::add_u64(table.first_sector, table.sector_count,
                                &table_end)) {
                derived_overflow = true;
                continue;
            }
            derived = std::max(derived, table_end);
        }
        if (!derived_overflow && derived != 0) {
            sector_bound = derived;
            bound_source = "derived";
            bound_valid = true;
        }
    }
    report.sector_bound = sector_bound;
    report.sector_bound_source = bound_source;
    report.sector_bound_valid = bound_valid;

    std::vector<SectorRef> sector_refs;
    std::vector<PhysicalRef> physical_refs;
    std::uint64_t total_expanded = 0;
    std::uint64_t total_compressed = 0;
    bool totals_overflow = false;

    // ---- Per-table / per-chunk audits ----
    for (std::size_t table_index = 0; table_index < report.tables.size();
         ++table_index) {
        MishTable& table = report.tables[table_index];
        const std::uint64_t ti = static_cast<std::uint64_t>(table_index);

        std::uint64_t table_end = 0;
        const bool table_span_valid =
            codec::add_u64(table.first_sector, table.sector_count,
                           &table_end);
        if (!table_span_valid) {
            add_finding(report.findings, FindingCode::SectorRangeOverflow,
                        Severity::Error,
                        "blkx[" + std::to_string(ti) +
                            "] FirstSectorNumber + SectorCount overflows "
                            "uint64",
                        ti, kInvalidIndex, 8);
        }

        for (std::size_t chunk_index = 0; chunk_index < table.entries.size();
             ++chunk_index) {
            ChunkEntry& chunk = table.entries[chunk_index];
            const std::uint64_t ci = static_cast<std::uint64_t>(chunk_index);

            if (chunk_carries_sectors(chunk.type_raw) &&
                chunk.sector_count != 0 && !chunk.logical_range_valid) {
                add_finding(report.findings, FindingCode::SectorRangeOverflow,
                            Severity::Error,
                            "blkx[" + std::to_string(ti) + "].chunk[" +
                                std::to_string(ci) +
                                "] logical sector interval overflows uint64 "
                                "(first=" +
                                std::to_string(table.first_sector) +
                                " offset=" +
                                std::to_string(chunk.sector_offset) +
                                " count=" +
                                std::to_string(chunk.sector_count) + ")",
                            ti, ci, 8 + 8);
            }

            if (chunk_carries_sectors(chunk.type_raw) &&
                chunk.sector_count != 0 && chunk.logical_range_valid) {
                if (table_span_valid && chunk.logical_end > table_end) {
                    add_finding(report.findings,
                                FindingCode::SectorExceedsTable,
                                Severity::Error,
                                "blkx[" + std::to_string(ti) + "].chunk[" +
                                    std::to_string(ci) + "] logical range [" +
                                    std::to_string(chunk.logical_start) +
                                    ", " +
                                    std::to_string(chunk.logical_end) +
                                    ") exceeds table range [" +
                                    std::to_string(table.first_sector) + ", " +
                                    std::to_string(table_end) + ")",
                                ti, ci);
                }

                if (bound_valid && chunk.logical_end > sector_bound) {
                    add_finding(report.findings,
                                FindingCode::SectorExceedsKolyLimit,
                                Severity::Error,
                                "blkx[" + std::to_string(ti) + "].chunk[" +
                                    std::to_string(ci) + "] logical sector "
                                    "range ends at " +
                                    std::to_string(chunk.logical_end) +
                                    " but koly.SectorCount bound is " +
                                    std::to_string(sector_bound) +
                                    " (source=" + bound_source + ")",
                                ti, ci);
                }

                sector_refs.push_back(
                    {chunk.logical_start, chunk.logical_end, ti, ci});
            }

            if (chunk.type_raw != kChunkEndMarker &&
                chunk.type_raw != kChunkComment) {
                if (!chunk.physical_range_valid) {
                    add_finding(report.findings,
                                FindingCode::PhysicalRangeOverflow,
                                Severity::Error,
                                "blkx[" + std::to_string(ti) + "].chunk[" +
                                    std::to_string(ci) +
                                    "] CompressedOffset + CompressedLength "
                                    "overflows uint64 (offset=" +
                                    std::to_string(
                                        chunk.compressed_offset) +
                                    " length=" +
                                    std::to_string(chunk.compressed_length) +
                                    ")",
                                ti, ci, 24);
                } else if (chunk.physical_end_relative >
                           koly.data_fork_length) {
                    add_finding(
                        report.findings,
                        FindingCode::PhysicalOutsideDataFork, Severity::Error,
                        "blkx[" + std::to_string(ti) + "].chunk[" +
                            std::to_string(ci) + "] physical extent [" +
                            std::to_string(chunk.compressed_offset) + ", " +
                            std::to_string(chunk.physical_end_relative) +
                            ") is outside DataFork of length " +
                            std::to_string(koly.data_fork_length),
                        ti, ci, 24);
                }

                if (chunk_has_physical_payload(chunk.type_raw) &&
                    chunk.compressed_length == 0 &&
                    chunk.sector_count != 0) {
                    add_finding(report.findings, FindingCode::DataChunkEmpty,
                                Severity::Error,
                                "blkx[" + std::to_string(ti) + "].chunk[" +
                                    std::to_string(ci) + "] type " +
                                    chunk_type_name(chunk.type_raw) +
                                    " declares " +
                                    std::to_string(chunk.sector_count) +
                                    " sectors but CompressedLength is zero",
                                ti, ci, 32);
                }

                if (chunk.type_raw == kChunkZero &&
                    chunk.compressed_length != 0) {
                    add_finding(
                        report.findings,
                        FindingCode::ZeroChunkWithPhysicalLength,
                        Severity::Warning,
                        "blkx[" + std::to_string(ti) + "].chunk[" +
                            std::to_string(ci) +
                            "] is a Zero block but carries CompressedLength=" +
                            std::to_string(chunk.compressed_length),
                        ti, ci, 32);
                }

                if (chunk.physical_range_valid &&
                    chunk.compressed_length != 0) {
                    physical_refs.push_back(
                        {chunk.compressed_offset,
                         chunk.physical_end_relative, ti, ci});
                }
            }

            if (chunk.expanded_bytes_valid) {
                std::uint64_t new_total = 0;
                if (!codec::add_u64(total_expanded, chunk.expanded_bytes,
                                     &new_total)) {
                    totals_overflow = true;
                    add_finding(report.findings,
                                FindingCode::ExpandedBytesOverflow,
                                Severity::Error,
                                "Aggregate expanded sector bytes overflow "
                                "uint64 at blkx[" + std::to_string(ti) +
                                    "].chunk[" + std::to_string(ci) + "]",
                                ti, ci);
                } else {
                    total_expanded = new_total;
                }
            } else if (chunk.sector_count != 0) {
                totals_overflow = true;
                add_finding(report.findings, FindingCode::ExpandedBytesOverflow,
                            Severity::Error,
                            "blkx[" + std::to_string(ti) + "].chunk[" +
                                std::to_string(ci) +
                                "] sector_count * 512 overflows uint64",
                            ti, ci, 16);
            }

            std::uint64_t new_compressed = 0;
            if (!codec::add_u64(total_compressed, chunk.compressed_length,
                                &new_compressed)) {
                totals_overflow = true;
                add_finding(report.findings, FindingCode::ExpandedBytesOverflow,
                            Severity::Error,
                            "Aggregate compressed bytes overflow uint64 at "
                            "blkx[" + std::to_string(ti) + "].chunk[" +
                                std::to_string(ci) + "]",
                            ti, ci);
            } else {
                total_compressed = new_compressed;
            }

            if (chunk.compressed_length != 0 &&
                chunk.expanded_bytes_valid &&
                chunk.expansion_ratio > options.max_block_expansion_ratio) {
                std::ostringstream message;
                message << "blkx[" << ti << "].chunk[" << ci << "] "
                        << chunk_type_name(chunk.type_raw)
                        << " decompression ratio " << chunk.expansion_ratio
                        << " (sector_bytes=" << chunk.expanded_bytes
                        << " / compressed_length="
                        << chunk.compressed_length
                        << ") exceeds per-block budget "
                        << options.max_block_expansion_ratio;
                add_finding(report.findings,
                            FindingCode::BlockExpansionRatioExceeded,
                            Severity::Error, message.str(), ti, ci);
            }
        }
    }

    // ---- Logical sector interval overlap across every table/chunk ----
    for (std::size_t i = 0; i < sector_refs.size(); ++i) {
        for (std::size_t j = i + 1; j < sector_refs.size(); ++j) {
            const SectorRef& a = sector_refs[i];
            const SectorRef& b = sector_refs[j];
            if (intervals_overlap(a.start, a.end, b.start, b.end)) {
                std::ostringstream message;
                message << "Logical sector interval overlap: blkx["
                        << a.table_index << "].chunk[" << a.chunk_index
                        << "] [" << a.start << ", " << a.end << ") vs blkx["
                        << b.table_index << "].chunk[" << b.chunk_index
                        << "] [" << b.start << ", " << b.end << ")";
                add_finding(report.findings,
                            FindingCode::SectorIntervalOverlap, Severity::Error,
                            message.str(), a.table_index, a.chunk_index);
            }
        }
    }

    // ---- Physical extent alias reuse across chunks ----
    for (std::size_t i = 0; i < physical_refs.size(); ++i) {
        for (std::size_t j = i + 1; j < physical_refs.size(); ++j) {
            const PhysicalRef& a = physical_refs[i];
            const PhysicalRef& b = physical_refs[j];
            if (intervals_overlap(a.start, a.end, b.start, b.end)) {
                std::ostringstream message;
                message << "Physical DataFork alias reuse: blkx["
                        << a.table_index << "].chunk[" << a.chunk_index
                        << "] extent [" << a.start << ", " << a.end
                        << ") is reused by blkx[" << b.table_index
                        << "].chunk[" << b.chunk_index << "] [" << b.start
                        << ", " << b.end << ")";
                add_finding(report.findings,
                            FindingCode::PhysicalAliasReuse, Severity::Error,
                            message.str(), a.table_index, a.chunk_index);
            }
        }
    }

    // ---- Aggregate decompression bomb policy ----
    report.total_expanded_bytes = total_expanded;
    report.total_compressed_bytes = total_compressed;
    report.totals_overflow = totals_overflow;

    if (!totals_overflow) {
        if (options.max_total_expanded_bytes != 0 &&
            total_expanded > options.max_total_expanded_bytes) {
            add_finding(report.findings,
                        FindingCode::TotalExpandedBytesCapExceeded,
                        Severity::Error,
                        "Total declared expanded bytes " +
                            std::to_string(total_expanded) +
                            " exceed absolute cap " +
                            std::to_string(options.max_total_expanded_bytes));
        }

        if (total_compressed != 0) {
            report.total_expansion_ratio =
                static_cast<double>(total_expanded) /
                static_cast<double>(total_compressed);
        } else if (total_expanded != 0) {
            report.total_expansion_ratio =
                std::numeric_limits<double>::infinity();
        }

        const bool total_ratio_exceeded =
            (total_compressed == 0 && total_expanded != 0) ||
            (total_compressed != 0 &&
             report.total_expansion_ratio >
                 options.max_total_expansion_ratio);
        if (total_ratio_exceeded) {
            std::ostringstream message;
            message << "Aggregate expansion ratio "
                    << report.total_expansion_ratio
                    << " (total sector bytes=" << total_expanded
                    << " / total compressed bytes=" << total_compressed
                    << ") exceeds total budget "
                    << options.max_total_expansion_ratio;
            add_finding(report.findings,
                        FindingCode::TotalExpansionRatioExceeded,
                        Severity::Error, message.str());
        }
    }

    report.safe = report.error_count() == 0;
    return report;
}

AuditReport audit_image(const std::vector<std::uint8_t>& image,
                        const AuditOptions& options) {
    return audit_image(image.data(), image.size(), options);
}

}  // namespace udif_guard
