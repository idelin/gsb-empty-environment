// Core SOM static consistency auditor. See include/somgate/som_gate.hpp for
// the public contract and src/som_layout.hpp for wire offsets.

#include "somgate/som_gate.hpp"

#include "byte_reader.hpp"
#include "som_layout.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <limits>
#include <sstream>
#include <utility>

namespace somgate {

using detail::ByteReader;
using detail::checked_add;
using detail::checked_mul;
using detail::json_escape;
using detail::kNoIndex;
using detail::to_hex;
using namespace somgate::layout;

namespace {

constexpr const char* kSchema = "somgate-report/1";

void add_finding(AuditReport& report, std::string code, std::string rule,
                 Severity severity, std::uint64_t offset, std::uint64_t index,
                 std::string detail) {
    report.findings.push_back(Finding{std::move(code), std::move(rule), severity,
                                     offset, index, std::move(detail)});
}

std::string severity_name(Severity severity) {
    switch (severity) {
        case Severity::Info:     return "info";
        case Severity::Warning:  return "warning";
        case Severity::Critical: return "critical";
    }
    return "unknown";
}

std::string verdict_name(Verdict verdict) {
    switch (verdict) {
        case Verdict::Accept: return "ACCEPT";
        case Verdict::Reject: return "REJECT";
        case Verdict::Error:  return "ERROR";
    }
    return "UNKNOWN";
}

struct HeaderImage {
    bool full = false;
    std::uint16_t system_id = 0;
    std::uint16_t magic = 0;
    std::uint32_t version_id = 0;
    std::uint32_t som_length = 0;
    std::uint32_t aux_loc = 0;
    std::uint32_t aux_size = 0;
    std::uint32_t space_loc = 0;
    std::uint32_t space_total = 0;
    std::uint32_t subspace_loc = 0;
    std::uint32_t subspace_total = 0;
    std::uint32_t loader_fix_loc = 0;
    std::uint32_t loader_fix_total = 0;
    std::uint32_t space_str_loc = 0;
    std::uint32_t space_str_size = 0;
    std::uint32_t init_array_loc = 0;
    std::uint32_t compiler_loc = 0;
    std::uint32_t symbol_loc = 0;
    std::uint32_t symbol_total = 0;
    std::uint32_t fixup_loc = 0;
    std::uint32_t fixup_total = 0;
    std::uint32_t symbol_str_loc = 0;
    std::uint32_t symbol_str_size = 0;
    std::uint32_t unloadable_loc = 0;
    std::uint32_t checksum = 0;
};

struct TableInfo {
    const char* label = "";
    std::uint64_t loc = 0;
    std::uint64_t count = 0;
    std::uint64_t stride = 1;
    std::uint64_t bytes = 0;
    std::uint64_t end = 0;
    bool present = false;
    bool range_ok = false;
    bool iterable = false;
};

struct SpaceRec {
    std::uint32_t name = 0;
    std::uint32_t flags = 0;
    std::uint32_t number = 0;
    std::uint32_t sub_index = 0;
    std::uint32_t sub_quantity = 0;
    std::uint32_t loader_fix_index = 0;
    std::uint32_t loader_fix_quantity = 0;
    std::uint32_t init_pointer_quantity = 0;
    std::uint64_t file_offset = 0;
};

struct SubspaceRec {
    std::uint32_t space_index = 0;
    std::uint32_t flags = 0;
    std::uint32_t file_loc_init = 0;
    std::uint32_t init_length = 0;
    std::uint32_t start = 0;
    std::uint32_t length = 0;
    std::uint32_t alignment = 0;
    std::uint32_t name = 0;
    std::uint32_t fix_index = 0;
    std::uint32_t fix_quantity = 0;
    std::uint64_t file_offset = 0;
};

struct FixupRec {
    std::uint32_t bits = 0;
    std::uint32_t subspace_offset = 0;
    std::uint32_t symbol_one = 0;
    std::uint32_t symbol_two = 0;
    std::uint32_t constant = 0;
    std::uint64_t file_offset = 0;
};

struct SymbolRec {
    std::uint32_t flags = 0;
    std::uint32_t name = 0;
    std::uint32_t flags2 = 0;
    std::uint32_t qualifier = 0;
    std::uint32_t info = 0;
    std::uint32_t value = 0;
    std::uint64_t file_offset = 0;
};

struct Interval {
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    std::uint64_t owner = 0; // record index / space index
};

struct Region {
    std::string name;
    std::uint64_t start = 0;
    std::uint64_t end = 0;
};

class SomAuditor {
public:
    SomAuditor(const ByteReader& reader, const AuditOptions& options,
               AuditReport& report)
        : reader_(reader), options_(options), report_(report) {}

    void run() {
        report_.summary.actual_size = reader_.size();
        read_identity();

        if (reader_.size() < HEADER_SIZE_CORE) {
            add_finding(report_, "SOM_E_HEADER_TRUNCATED", "header",
                        Severity::Critical, reader_.size(), kNoIndex,
                        "SOM main header needs at least " +
                            std::to_string(HEADER_SIZE_CORE) +
                            " bytes (core dictionary pointers); buffer has " +
                            std::to_string(reader_.size()) + " bytes");
            return;
        }

        read_header();
        check_identity();
        validate_tables();
        check_region_overlaps();
        audit_aux_area();
        audit_space_dictionary();
        audit_subspace_dictionary();
        audit_fixup_table();
        audit_symbol_dictionary();
        audit_entry_point();
    }

private:
    const ByteReader& reader_;
    const AuditOptions& options_;
    AuditReport& report_;
    HeaderImage header_;

    TableInfo header_region_;
    TableInfo aux_region_;
    TableInfo space_table_;
    TableInfo subspace_table_;
    TableInfo loader_fix_table_;
    TableInfo space_string_table_;
    TableInfo symbol_table_;
    TableInfo fixup_table_;
    TableInfo symbol_string_table_;

    std::vector<SpaceRec> spaces_;
    std::vector<SubspaceRec> subspaces_;
    std::vector<FixupRec> fixups_;
    std::vector<SymbolRec> symbols_;

    void add(const std::string& code, const std::string& rule, Severity sev,
             std::uint64_t offset, std::uint64_t index, std::string detail) {
        add_finding(report_, code, rule, sev, offset, index, std::move(detail));
    }

    void read_identity() {
        std::uint16_t value = 0;
        if (reader_.u16be(HDR_SYSTEM_ID, value)) {
            header_.system_id = value;
            report_.summary.system_id = value;
        }
        if (reader_.u16be(HDR_A_MAGIC, value)) {
            header_.magic = value;
            report_.summary.magic = value;
        }
    }

    void read_header() {
        header_.full = reader_.size() >= HEADER_SIZE_FULL;
        auto u32 = [&](std::size_t off) -> std::uint32_t {
            std::uint32_t value = 0;
            reader_.u32be(off, value);
            return value;
        };
        header_.version_id = u32(HDR_VERSION_ID);
        header_.som_length = u32(HDR_SOM_LENGTH);
        header_.aux_loc = u32(HDR_AUX_LOC);
        header_.aux_size = u32(HDR_AUX_SIZE);
        header_.space_loc = u32(HDR_SPACE_LOC);
        header_.space_total = u32(HDR_SPACE_TOTAL);
        header_.subspace_loc = u32(HDR_SUBSPACE_LOC);
        header_.subspace_total = u32(HDR_SUBSPACE_TOTAL);

        if (header_.full) {
            header_.loader_fix_loc = u32(HDR_LOADER_FIX_LOC);
            header_.loader_fix_total = u32(HDR_LOADER_FIX_TOTAL);
            header_.space_str_loc = u32(HDR_SPACE_STR_LOC);
            header_.space_str_size = u32(HDR_SPACE_STR_SIZE);
            header_.init_array_loc = u32(HDR_INIT_ARRAY_LOC);
            header_.compiler_loc = u32(HDR_COMPILER_LOC);
            header_.symbol_loc = u32(HDR_SYMBOL_LOC);
            header_.symbol_total = u32(HDR_SYMBOL_TOTAL);
            header_.fixup_loc = u32(HDR_FIXUP_LOC);
            header_.fixup_total = u32(HDR_FIXUP_TOTAL);
            header_.symbol_str_loc = u32(HDR_SYMBOL_STR_LOC);
            header_.symbol_str_size = u32(HDR_SYMBOL_STR_SIZE);
            header_.unloadable_loc = u32(HDR_UNLOADABLE_LOC);
            header_.checksum = u32(HDR_CHECKSUM);
        }

        report_.summary.version_id = header_.version_id;
        report_.summary.som_length = header_.som_length;
        report_.summary.space_total = header_.space_total;
        report_.summary.subspace_total = header_.subspace_total;
        report_.summary.symbol_total = header_.symbol_total;
        report_.summary.fixup_total = header_.fixup_total;
        report_.summary.loader_fixup_total = header_.loader_fix_total;
    }

    void check_identity() {
        bool sid_known = header_.system_id == SOM_SID_PARISC_1_0 ||
                         header_.system_id == SOM_SID_PARISC_1_1 ||
                         header_.system_id == SOM_SID_PARISC_2_0;
        bool magic_known = header_.magic == SOM_LIB_EXEC ||
                           header_.magic == SOM_RELOCATABLE ||
                           header_.magic == SOM_EXEC_NONSHARE ||
                           header_.magic == SOM_EXEC_SHARE ||
                           header_.magic == SOM_EXEC_DEMAND ||
                           header_.magic == SOM_LIB_DYN ||
                           header_.magic == SOM_LIB_SHARE;
        report_.summary.recognized = sid_known && magic_known;

        if (!options_.require_known_identity) {
            return;
        }
        if (!sid_known) {
            add("SOM_E_BAD_SYSTEM_ID", "identity", Severity::Critical,
                HDR_SYSTEM_ID, kNoIndex,
                "unknown SOM system_id " + to_hex(header_.system_id) +
                    " (expected HP-PA 0x020b/0x0210/0x0214)");
        }
        if (!magic_known) {
            add("SOM_E_BAD_MAGIC", "identity", Severity::Critical, HDR_A_MAGIC,
                kNoIndex,
                "unknown SOM a_magic " + to_hex(header_.magic) +
                    " (expected SOM container magic 0x0104..0x010e)");
        }
    }

    /// Validate a count*stride table range with overflow checks.
    TableInfo validate_table(const char* label, std::uint32_t loc,
                             std::uint32_t count, std::uint64_t stride) {
        TableInfo table;
        table.label = label;
        table.loc = loc;
        table.count = count;
        table.stride = stride;
        table.present = (loc != 0 || count != 0);
        if (!table.present) {
            table.range_ok = true;
            return table;
        }

        if (static_cast<std::uint64_t>(count) > options_.max_records_per_table) {
            add("SOM_E_TABLE_COUNT_LIMIT", "table-bounds", Severity::Critical,
                loc, count,
                std::string(label) + " declares " + std::to_string(count) +
                    " records, exceeding gateway limit " +
                    std::to_string(options_.max_records_per_table));
        }

        std::uint64_t bytes = 0;
        if (!checked_mul(count, stride, bytes)) {
            add("SOM_E_DIMENSION_OVERFLOW", "integer-wrap", Severity::Critical,
                loc, count,
                std::string(label) + " dimension product count(" +
                    std::to_string(count) + ") * stride(" +
                    std::to_string(stride) + ") overflows uint64");
            return table;
        }
        table.bytes = bytes;

        std::uint64_t end = 0;
        if (!checked_add(static_cast<std::uint64_t>(loc), bytes, end)) {
            add("SOM_E_DIMENSION_OVERFLOW", "integer-wrap", Severity::Critical,
                loc, count,
                std::string(label) + " range end offset overflows uint64");
            return table;
        }
        table.end = end;

        if (bytes > 0xFFFFFFFFULL) {
            add("SOM_E_DIMENSION_OVERFLOW", "integer-wrap", Severity::Critical,
                loc, count,
                std::string(label) + " dimension product " +
                    std::to_string(count) + " * " + std::to_string(stride) +
                    " = " + std::to_string(bytes) +
                    " exceeds 32-bit range; a naive 32-bit parser wraps to " +
                    to_hex(static_cast<std::uint32_t>(bytes & 0xFFFFFFFFULL)));
        }

        const bool u32_offset_wrap = end > 0xFFFFFFFFULL;
        if (end > reader_.size()) {
            const char* code = u32_offset_wrap ? "SOM_E_OFFSET_WRAP"
                                                : "SOM_E_TABLE_OUT_OF_RANGE";
            add(code, "table-bounds", Severity::Critical, loc, count,
                std::string(label) + " range [" + to_hex(loc) + ", " +
                    to_hex(end) + ") (count=" + std::to_string(count) +
                    ", stride=" + std::to_string(stride) +
                    ") exceeds image size " + to_hex(reader_.size()) +
                    (u32_offset_wrap ? "; 32-bit offset arithmetic wraps" : ""));
        } else {
            table.range_ok = true;
            table.iterable =
                static_cast<std::uint64_t>(count) <= options_.max_records_per_table;
        }
        return table;
    }

    void validate_tables() {
        header_region_.label = "main-header";
        header_region_.loc = 0;
        header_region_.count = 1;
        header_region_.stride = 1;
        header_region_.bytes =
            std::min<std::uint64_t>(reader_.size(), HEADER_SIZE_FULL);
        header_region_.end = header_region_.bytes;
        header_region_.present = true;
        header_region_.range_ok = true;

        aux_region_ = validate_table("auxiliary-headers", header_.aux_loc,
                                      header_.aux_size, 1);
        space_table_ = validate_table("space-dictionary", header_.space_loc,
                                       header_.space_total, SPACE_RECORD_SIZE);
        subspace_table_ = validate_table("subspace-dictionary",
                                          header_.subspace_loc,
                                          header_.subspace_total,
                                          SUBSPACE_RECORD_SIZE);
        loader_fix_table_ = validate_table("loader-fixup-table",
                                            header_.loader_fix_loc,
                                            header_.loader_fix_total,
                                            FIXUP_RECORD_SIZE);
        space_string_table_ = validate_table("space-string-table",
                                              header_.space_str_loc,
                                              header_.space_str_size, 1);
        symbol_table_ = validate_table("symbol-dictionary", header_.symbol_loc,
                                       header_.symbol_total,
                                       SYMBOL_RECORD_SIZE);
        fixup_table_ = validate_table("fixup-request-table", header_.fixup_loc,
                                       header_.fixup_total, FIXUP_RECORD_SIZE);
        symbol_string_table_ = validate_table("symbol-string-table",
                                                header_.symbol_str_loc,
                                                header_.symbol_str_size, 1);
    }

    /// Cross-table byte-range overlap detection (malicious offset overlap).
    void check_region_overlaps() {
        std::vector<Region> regions;
        auto push = [&](const TableInfo& table) {
            if (!table.present || table.bytes == 0) {
                return;
            }
            Region region;
            region.name = table.label;
            region.start = table.loc;
            region.end = table.end;
            regions.push_back(std::move(region));
        };
        push(header_region_);
        push(aux_region_);
        push(space_table_);
        push(subspace_table_);
        push(loader_fix_table_);
        push(space_string_table_);
        push(symbol_table_);
        push(fixup_table_);
        push(symbol_string_table_);

        for (std::size_t i = 0; i < regions.size(); ++i) {
            for (std::size_t j = i + 1; j < regions.size(); ++j) {
                const Region& a = regions[i];
                const Region& b = regions[j];
                if (a.start < b.end && b.start < a.end) {
                    std::uint64_t overlap_start = std::max(a.start, b.start);
                    add("SOM_E_REGION_OVERLAP", "offset-overlap",
                        Severity::Critical, overlap_start, kNoIndex,
                        std::string("declared regions overlap: ") + a.name +
                            " [" + to_hex(a.start) + "," + to_hex(a.end) + ") vs " +
                            b.name + " [" + to_hex(b.start) + "," + to_hex(b.end) +
                            ")");
                }
            }
        }
    }

    void audit_aux_area() {
        if (!aux_region_.range_ok || header_.aux_size < AUX_ID_SIZE) {
            return;
        }
        std::uint32_t aux_id = 0;
        std::uint32_t aux_flags = 0;
        std::uint32_t aux_length = 0;
        reader_.u32be(header_.aux_loc + 0, aux_id);
        reader_.u32be(header_.aux_loc + 4, aux_flags);
        reader_.u32be(header_.aux_loc + 8, aux_length);

        // The executable auxiliary header carries text/data file extents.
        // These are cross-checked as warnings: they are not one of the four
        // target classes and variant aux layouts exist.
        if (header_.aux_size >= EXEC_AUXHDR_SIZE) {
            auto field = [&](std::size_t off) -> std::uint32_t {
                std::uint32_t value = 0;
                reader_.u32be(header_.aux_loc + off, value);
                return value;
            };
            std::uint32_t t_file = field(EXEC_TFILE);
            std::uint32_t t_size = field(EXEC_TSIZE);
            std::uint32_t d_file = field(EXEC_DFILE);
            std::uint32_t d_size = field(EXEC_DSIZE);
            check_extent_warning("exec-text-segment", t_file, t_size);
            check_extent_warning("exec-data-segment", d_file, d_size);
            (void)aux_id;
            (void)aux_flags;
            (void)aux_length;
        }
    }

    void check_extent_warning(const char* label, std::uint32_t offset,
                              std::uint32_t length) {
        if (length == 0) {
            return;
        }
        std::uint64_t end = 0;
        if (!checked_add(offset, length, end) || end > reader_.size()) {
            add("SOM_W_SEGMENT_EXTENT", "segment-bounds", Severity::Warning,
                offset, kNoIndex,
                std::string(label) + " extent [" + to_hex(offset) + "," +
                    to_hex(end) + ") is outside the image");
        }
    }

    /// Validate a name_pt byte offset into a string table.
    void check_string_ref(const TableInfo& string_table, std::uint32_t name_offset,
                          const char* owner, std::uint64_t record_index,
                          std::uint64_t field_file_offset) {
        if (!string_table.present || !string_table.range_ok) {
            if (name_offset != 0) {
                add("SOM_E_STRING_TABLE_UNAVAILABLE", "string-index",
                    Severity::Critical, field_file_offset, record_index,
                    std::string(owner) + " name index " +
                        std::to_string(name_offset) +
                        " references a missing or out-of-range string table");
            }
            return;
        }
        const std::uint64_t table_size = string_table.bytes;
        if (static_cast<std::uint64_t>(name_offset) >= table_size) {
            add("SOM_E_STRING_INDEX_OOB", "string-index", Severity::Critical,
                string_table.loc + name_offset, record_index,
                std::string(owner) + " illegal string index " +
                    std::to_string(name_offset) + " (u32 name_pt) is outside "
                    "string table of " + std::to_string(table_size) + " bytes");
            return;
        }

        const std::uint64_t start = string_table.loc + name_offset;
        const std::uint64_t stop = string_table.end;
        bool terminated = false;
        for (std::uint64_t pos = start; pos < stop; ++pos) {
            std::uint8_t byte = 0;
            if (reader_.u8(pos, byte) && byte == 0) {
                terminated = true;
                break;
            }
        }
        if (!terminated) {
            add("SOM_E_STRING_NOT_TERMINATED", "string-index",
                Severity::Critical, field_file_offset, record_index,
                std::string(owner) + " string at index " +
                    std::to_string(name_offset) +
                    " is not NUL-terminated within its string table");
        }
    }

    void audit_space_dictionary() {
        if (!space_table_.iterable) {
            return;
        }
        spaces_.reserve(static_cast<std::size_t>(header_.space_total));
        std::vector<Interval> subspace_slices;
        subspace_slices.reserve(header_.space_total);

        std::vector<std::uint32_t> seen_numbers;
        seen_numbers.reserve(header_.space_total);

        for (std::uint32_t i = 0; i < header_.space_total; ++i) {
            const std::uint64_t base =
                space_table_.loc + static_cast<std::uint64_t>(i) * SPACE_RECORD_SIZE;
            SpaceRec rec;
            rec.file_offset = base;
            reader_.u32be(base + SP_NAME, rec.name);
            reader_.u32be(base + SP_FLAGS, rec.flags);
            reader_.u32be(base + SP_NUMBER, rec.number);
            reader_.u32be(base + SP_SUB_INDEX, rec.sub_index);
            reader_.u32be(base + SP_SUB_QUANTITY, rec.sub_quantity);
            reader_.u32be(base + SP_LOADER_FIX_IDX, rec.loader_fix_index);
            reader_.u32be(base + SP_LOADER_FIX_QTY, rec.loader_fix_quantity);
            reader_.u32be(base + SP_INIT_PTR_QTY, rec.init_pointer_quantity);
            spaces_.push_back(rec);

            check_string_ref(space_string_table_, rec.name, "space-dictionary",
                             i, base + SP_NAME);

            if (std::find(seen_numbers.begin(), seen_numbers.end(), rec.number) !=
                seen_numbers.end()) {
                add("SOM_W_DUPLICATE_SPACE_NUMBER", "space-dictionary",
                    Severity::Warning, base + SP_NUMBER, i,
                    "duplicate space_number " + std::to_string(rec.number));
            }
            seen_numbers.push_back(rec.number);

            std::uint64_t slice_end = 0;
            if (!checked_add(rec.sub_index, rec.sub_quantity, slice_end) ||
                slice_end > header_.subspace_total) {
                add("SOM_E_SPACE_SUBSPACE_SLICE_OOB", "space-slice",
                    Severity::Critical, base + SP_SUB_INDEX, i,
                    "space " + std::to_string(i) + " subspace slice [" +
                        std::to_string(rec.sub_index) + ", " +
                        std::to_string(slice_end) + ") exceeds subspace total " +
                        std::to_string(header_.subspace_total));
            } else {
                subspace_slices.push_back(
                    Interval{rec.sub_index, slice_end, i});
            }

            std::uint64_t fix_end = 0;
            if (!checked_add(rec.loader_fix_index, rec.loader_fix_quantity,
                             fix_end) ||
                fix_end > header_.loader_fix_total) {
                add("SOM_E_LOADER_FIX_SLICE_OOB", "relocation-slice",
                    Severity::Critical, base + SP_LOADER_FIX_IDX, i,
                    "space " + std::to_string(i) + " loader-fix slice [" +
                        std::to_string(rec.loader_fix_index) + ", " +
                        std::to_string(fix_end) + ") exceeds loader fixup total " +
                        std::to_string(header_.loader_fix_total));
            }
        }

        detect_interval_overlaps(subspace_slices, "SOM_E_SPACE_SLICE_OVERLAP",
                                 "space-subspace-slice",
                                 "space dictionary subspace-index slices overlap");
        detect_slice_gaps(subspace_slices, header_.subspace_total);
    }

    void audit_subspace_dictionary() {
        if (!subspace_table_.iterable) {
            return;
        }
        subspaces_.reserve(header_.subspace_total);
        std::vector<Interval> address_intervals;
        address_intervals.reserve(header_.subspace_total);

        for (std::uint32_t j = 0; j < header_.subspace_total; ++j) {
            const std::uint64_t base =
                subspace_table_.loc +
                static_cast<std::uint64_t>(j) * SUBSPACE_RECORD_SIZE;
            SubspaceRec rec;
            rec.file_offset = base;
            reader_.u32be(base + SS_SPACE_INDEX, rec.space_index);
            reader_.u32be(base + SS_FLAGS, rec.flags);
            reader_.u32be(base + SS_FILE_LOC_INIT, rec.file_loc_init);
            reader_.u32be(base + SS_INIT_LENGTH, rec.init_length);
            reader_.u32be(base + SS_START, rec.start);
            reader_.u32be(base + SS_LENGTH, rec.length);
            reader_.u32be(base + SS_ALIGNMENT, rec.alignment);
            reader_.u32be(base + SS_NAME, rec.name);
            reader_.u32be(base + SS_FIX_INDEX, rec.fix_index);
            reader_.u32be(base + SS_FIX_QUANTITY, rec.fix_quantity);
            subspaces_.push_back(rec);

            if (rec.space_index >= header_.space_total) {
                add("SOM_E_SUBSPACE_SPACE_REF_OOB", "space-ref",
                    Severity::Critical, base + SS_SPACE_INDEX, j,
                    "subspace " + std::to_string(j) + " references space index " +
                        std::to_string(rec.space_index) + " but space_total=" +
                        std::to_string(header_.space_total));
            }

            check_string_ref(space_string_table_, rec.name, "subspace-dictionary",
                             j, base + SS_NAME);

            std::uint64_t addr_end = 0;
            if (!checked_add(rec.start, rec.length, addr_end)) {
                add("SOM_E_SUBSPACE_ADDR_WRAP", "integer-wrap",
                    Severity::Critical, base + SS_START, j,
                    "subspace " + std::to_string(j) + " start+length overflows");
            } else if (addr_end > SOM_SPACE_ADDRESS_LIMIT) {
                add("SOM_E_SUBSPACE_ADDR_WRAP", "integer-wrap",
                    Severity::Critical, base + SS_START, j,
                    "subspace " + std::to_string(j) + " address interval [" +
                        to_hex(rec.start) + "," + to_hex(addr_end) +
                        ") exceeds the 2^32-byte SOM space address range" +
                        (addr_end > 0xFFFFFFFFULL ? "; u32 wraparound" : ""));
            } else if (rec.length != 0) {
                address_intervals.push_back(
                    Interval{rec.start, addr_end, j});
            }

            std::uint64_t file_end = 0;
            if (!checked_add(rec.file_loc_init, rec.init_length, file_end) ||
                file_end > reader_.size()) {
                add("SOM_E_SUBSPACE_FILE_EXTENT_OOB", "file-extent",
                    Severity::Critical, base + SS_FILE_LOC_INIT, j,
                    "subspace " + std::to_string(j) + " initialization extent [" +
                        to_hex(rec.file_loc_init) + "," + to_hex(file_end) +
                        ") exceeds image size " + to_hex(reader_.size()));
            }

            std::uint64_t fix_end = 0;
            if (!checked_add(rec.fix_index, rec.fix_quantity, fix_end) ||
                fix_end > header_.fixup_total) {
                add("SOM_E_FIXUP_SLICE_OOB", "relocation-slice",
                    Severity::Critical, base + SS_FIX_INDEX, j,
                    "subspace " + std::to_string(j) + " fixup slice [" +
                        std::to_string(rec.fix_index) + ", " +
                        std::to_string(fix_end) + ") exceeds fixup total " +
                        std::to_string(header_.fixup_total));
            }
        }

        // Address interval overlap is per containing space: sort by
        // (space index, start, end) so each space forms one contiguous group.
        std::sort(address_intervals.begin(), address_intervals.end(),
                  [&](const Interval& a, const Interval& b) {
                      const std::uint64_t space_a =
                          subspaces_[a.owner].space_index;
                      const std::uint64_t space_b =
                          subspaces_[b.owner].space_index;
                      if (space_a != space_b) return space_a < space_b;
                      if (a.start != b.start) return a.start < b.start;
                      return a.end < b.end;
                  });
        std::size_t pos = 0;
        while (pos < address_intervals.size()) {
            std::uint64_t space = subspaces_[address_intervals[pos].owner].space_index;
            std::size_t end_group = pos + 1;
            while (end_group < address_intervals.size() &&
                   subspaces_[address_intervals[end_group].owner].space_index == space) {
                ++end_group;
            }
            std::uint64_t farthest_end = 0;
            std::uint64_t farthest_owner = kNoIndex;
            for (std::size_t k = pos; k < end_group; ++k) {
                const Interval& iv = address_intervals[k];
                if (iv.start < farthest_end) {
                    add("SOM_E_SUBSPACE_ADDR_OVERLAP", "space-interval-overlap",
                        Severity::Critical, iv.start, iv.owner,
                        "subspace address interval [" + to_hex(iv.start) + "," +
                            to_hex(iv.end) + ") of subspace " +
                            std::to_string(iv.owner) +
                            " overlaps interval ending at " +
                            to_hex(farthest_end) + " owned by subspace " +
                            std::to_string(farthest_owner) +
                            " within space " + std::to_string(space));
                }
                if (iv.end > farthest_end) {
                    farthest_end = iv.end;
                    farthest_owner = iv.owner;
                }
            }
            pos = end_group;
        }
    }

    void audit_fixup_table() {
        if (fixup_table_.iterable) {
            fixups_.reserve(header_.fixup_total);
            for (std::uint32_t k = 0; k < header_.fixup_total; ++k) {
                const std::uint64_t base =
                    fixup_table_.loc +
                    static_cast<std::uint64_t>(k) * FIXUP_RECORD_SIZE;
                FixupRec rec;
                rec.file_offset = base;
                reader_.u32be(base + FX_BITS, rec.bits);
                reader_.u32be(base + FX_SUBSPACE_OFFSET, rec.subspace_offset);
                reader_.u32be(base + FX_SYMBOL_ONE, rec.symbol_one);
                reader_.u32be(base + FX_SYMBOL_TWO, rec.symbol_two);
                reader_.u32be(base + FX_CONSTANT, rec.constant);
                fixups_.push_back(rec);

                if (rec.symbol_one >= header_.symbol_total) {
                    add("SOM_E_RELOC_SYMBOL_OOB", "relocation-target",
                        Severity::Critical, base + FX_SYMBOL_ONE, k,
                        "fixup " + std::to_string(k) +
                            " references symbol index " +
                            std::to_string(rec.symbol_one) + " but symbol_total=" +
                            std::to_string(header_.symbol_total));
                }
            }
        }

        // Map each subspace's fixup slice onto its target subspace length.
        if (!fixup_table_.iterable) {
            return;
        }
        for (std::size_t s = 0; s < subspaces_.size(); ++s) {
            const SubspaceRec& ss = subspaces_[s];
            std::uint64_t slice_end = 0;
            if (!checked_add(ss.fix_index, ss.fix_quantity, slice_end)) {
                continue;
            }
            if (slice_end > header_.fixup_total) {
                continue; // reported by the subspace audit
            }
            for (std::uint64_t k = ss.fix_index; k < slice_end; ++k) {
                const FixupRec& fx = fixups_[static_cast<std::size_t>(k)];
                if (fx.subspace_offset >= ss.length) {
                    add("SOM_E_RELOC_TARGET_OOB", "relocation-target",
                        Severity::Critical, fx.file_offset + FX_SUBSPACE_OFFSET, k,
                        "fixup " + std::to_string(k) + " target offset " +
                            to_hex(fx.subspace_offset) +
                            " is outside subspace " +
                            std::to_string(s) +
                            " length " + to_hex(ss.length));
                }
            }
        }
    }

    void audit_symbol_dictionary() {
        if (!symbol_table_.iterable) {
            return;
        }
        symbols_.reserve(header_.symbol_total);
        for (std::uint32_t k = 0; k < header_.symbol_total; ++k) {
            const std::uint64_t base =
                symbol_table_.loc +
                static_cast<std::uint64_t>(k) * SYMBOL_RECORD_SIZE;
            SymbolRec rec;
            rec.file_offset = base;
            reader_.u32be(base + SYM_FLAGS, rec.flags);
            reader_.u32be(base + SYM_NAME, rec.name);
            reader_.u32be(base + SYM_FLAGS2, rec.flags2);
            reader_.u32be(base + SYM_QUALIFIER, rec.qualifier);
            reader_.u32be(base + SYM_INFO, rec.info);
            reader_.u32be(base + SYM_VALUE, rec.value);
            symbols_.push_back(rec);

            check_string_ref(symbol_string_table_, rec.name, "symbol-dictionary",
                             k, base + SYM_NAME);

            if (rec.qualifier != 0 && rec.qualifier >= header_.symbol_total) {
                add("SOM_W_SYMBOL_QUALIFIER_OOB", "symbol-index",
                    Severity::Warning, base + SYM_QUALIFIER, k,
                    "symbol " + std::to_string(k) + " qualifier index " +
                        std::to_string(rec.qualifier) + " exceeds symbol total " +
                        std::to_string(header_.symbol_total));
            }
        }
    }

    void audit_entry_point() {
        std::uint32_t entry_space = 0;
        std::uint32_t entry_subspace = 0;
        reader_.u32be(HDR_ENTRY_SPACE, entry_space);
        reader_.u32be(HDR_ENTRY_SUBSPACE, entry_subspace);
        if (entry_space >= header_.space_total) {
            add("SOM_W_ENTRY_SPACE_OOB", "entry-point", Severity::Warning,
                HDR_ENTRY_SPACE, kNoIndex,
                "entry_space " + std::to_string(entry_space) +
                    " exceeds space_total " + std::to_string(header_.space_total));
        }
        if (entry_subspace >= header_.subspace_total) {
            add("SOM_W_ENTRY_SUBSPACE_OOB", "entry-point", Severity::Warning,
                HDR_ENTRY_SUBSPACE, kNoIndex,
                "entry_subspace " + std::to_string(entry_subspace) +
                    " exceeds subspace_total " +
                    std::to_string(header_.subspace_total));
        }
        if (header_.som_length != 0 && header_.som_length > reader_.size()) {
            add("SOM_W_SOM_LENGTH", "header", Severity::Warning, HDR_SOM_LENGTH,
                kNoIndex,
                "som_length " + std::to_string(header_.som_length) +
                    " exceeds actual image size " +
                    std::to_string(reader_.size()));
        }
    }

    /// Sweep interval overlap with deterministic per-interval findings.
    void detect_interval_overlaps(std::vector<Interval>& intervals,
                                  const char* code, const char* rule,
                                  const char* message) {
        std::sort(intervals.begin(), intervals.end(),
                  [](const Interval& a, const Interval& b) {
                      if (a.start != b.start) return a.start < b.start;
                      return a.end < b.end;
                  });
        std::uint64_t farthest_end = 0;
        std::uint64_t farthest_owner = kNoIndex;
        for (const Interval& iv : intervals) {
            if (iv.start < farthest_end) {
                add(code, rule, Severity::Critical, iv.start, iv.owner,
                    std::string(message) + ": interval [" +
                        std::to_string(iv.start) + "," +
                        std::to_string(iv.end) + ") owned by index " +
                        std::to_string(iv.owner) + " overlaps interval ending " +
                        std::to_string(farthest_end) + " owned by index " +
                        std::to_string(farthest_owner));
            }
            if (iv.end > farthest_end) {
                farthest_end = iv.end;
                farthest_owner = iv.owner;
            }
        }
    }

    void detect_slice_gaps(const std::vector<Interval>& slices,
                           std::uint32_t total) {
        std::vector<Interval> sorted = slices;
        std::sort(sorted.begin(), sorted.end(),
                  [](const Interval& a, const Interval& b) {
                      return a.start < b.start;
                  });
        std::uint64_t cursor = 0;
        for (const Interval& iv : sorted) {
            if (iv.start > cursor && cursor < total) {
                add("SOM_W_SPACE_SLICE_GAP", "space-slice", Severity::Warning,
                    cursor, kNoIndex,
                    "subspace dictionary indices [" + std::to_string(cursor) +
                        ", " + std::to_string(iv.start) +
                        ") are not claimed by any space record");
            }
            if (iv.end > cursor) {
                cursor = iv.end;
            }
            if (cursor >= total) {
                break;
            }
        }
        if (cursor < total) {
            add("SOM_W_SPACE_SLICE_GAP", "space-slice", Severity::Warning,
                cursor, kNoIndex,
                "subspace dictionary indices [" + std::to_string(cursor) + ", " +
                    std::to_string(total) + ") are not claimed by any space record");
        }
    }
};

void finalize_report(AuditReport& report) {
    std::sort(report.findings.begin(), report.findings.end(),
              [](const Finding& a, const Finding& b) {
                  if (a.code != b.code) return a.code < b.code;
                  if (a.offset != b.offset) return a.offset < b.offset;
                  if (a.index != b.index) return a.index < b.index;
                  return a.detail < b.detail;
              });
    bool critical = false;
    for (const Finding& finding : report.findings) {
        if (finding.severity == Severity::Critical) {
            critical = true;
            break;
        }
    }
    report.verdict = critical ? Verdict::Reject : Verdict::Accept;
    report.verdict_token = verdict_name(report.verdict);
}

std::string build_json(const AuditReport& report, bool pretty) {
    const std::string nl = pretty ? "\n" : "";
    const std::string ind1 = pretty ? "  " : "";
    const std::string ind2 = pretty ? "    " : "";
    const std::string ind3 = pretty ? "      " : "";
    std::ostringstream out;
    out << "{" << nl;
    out << ind1 << "\"schema\":\"" << kSchema << "\"," << nl;
    out << ind1 << "\"verdict\":\"" << verdict_name(report.verdict) << "\"," << nl;
    out << ind1 << "\"verdict_token\":\"" << json_escape(report.verdict_token)
        << "\"," << nl;
    out << ind1 << "\"critical_count\":" << report.critical_count() << "," << nl;
    if (!report.error_message.empty()) {
        out << ind1 << "\"error\":\"" << json_escape(report.error_message) << "\","
            << nl;
    }
    const ContainerSummary& s = report.summary;
    out << ind1 << "\"summary\":{" << nl;
    out << ind2 << "\"recognized\":" << (s.recognized ? "true" : "false") << ","
        << nl;
    out << ind2 << "\"system_id\":" << s.system_id << "," << nl;
    out << ind2 << "\"magic\":" << s.magic << "," << nl;
    out << ind2 << "\"version_id\":" << s.version_id << "," << nl;
    out << ind2 << "\"som_length\":" << s.som_length << "," << nl;
    out << ind2 << "\"actual_size\":" << s.actual_size << "," << nl;
    out << ind2 << "\"space_total\":" << s.space_total << "," << nl;
    out << ind2 << "\"subspace_total\":" << s.subspace_total << "," << nl;
    out << ind2 << "\"symbol_total\":" << s.symbol_total << "," << nl;
    out << ind2 << "\"fixup_total\":" << s.fixup_total << "," << nl;
    out << ind2 << "\"loader_fixup_total\":" << s.loader_fixup_total << nl;
    out << ind1 << "}," << nl;
    out << ind1 << "\"findings\":[";
    for (std::size_t i = 0; i < report.findings.size(); ++i) {
        const Finding& f = report.findings[i];
        out << (i == 0 ? nl : "," + nl);
        out << ind2 << "{" << nl;
        out << ind3 << "\"code\":\"" << json_escape(f.code) << "\"," << nl;
        out << ind3 << "\"rule\":\"" << json_escape(f.rule) << "\"," << nl;
        out << ind3 << "\"severity\":\"" << severity_name(f.severity) << "\"," << nl;
        if (f.offset == kNoIndex) {
            out << ind3 << "\"offset\":null," << nl;
        } else {
            out << ind3 << "\"offset\":" << f.offset << "," << nl;
        }
        if (f.index == kNoIndex) {
            out << ind3 << "\"index\":null," << nl;
        } else {
            out << ind3 << "\"index\":" << f.index << "," << nl;
        }
        out << ind3 << "\"detail\":\"" << json_escape(f.detail) << "\"" << nl;
        out << ind2 << "}";
    }
    if (!report.findings.empty()) {
        out << nl << ind1 << "]" << nl;
    } else {
        out << "]" << nl;
    }
    out << "}" << nl;
    return out.str();
}

} // namespace

const char* version_string() noexcept {
    return "1.0.0";
}

const char* severity_token(Severity severity) noexcept {
    switch (severity) {
        case Severity::Info:     return "info";
        case Severity::Warning:  return "warning";
        case Severity::Critical: return "critical";
    }
    return "unknown";
}

std::size_t AuditReport::critical_count() const {
    std::size_t count = 0;
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::Critical) {
            ++count;
        }
    }
    return count;
}

std::string AuditReport::to_json() const {
    return build_json(*this, true);
}

std::string AuditReport::to_json_compact() const {
    return build_json(*this, false);
}

std::string AuditReport::to_line() const {
    std::ostringstream out;
    out << verdict_token << " critical=" << critical_count()
        << " findings=" << findings.size();
    if (!findings.empty()) {
        out << " codes=";
        for (std::size_t i = 0; i < findings.size(); ++i) {
            if (i) out << ',';
            out << findings[i].code;
        }
    }
    return out.str();
}

AuditReport audit_memory(const std::uint8_t* data, std::size_t size,
                         const AuditOptions& options) {
    AuditReport report;
    report.verdict_token = verdict_name(Verdict::Reject);
    if (data == nullptr || size == 0) {
        add_finding(report, "SOM_E_EMPTY_INPUT", "input", Severity::Critical,
                    0, kNoIndex, "empty or null SOM container");
        finalize_report(report);
        return report;
    }

    ByteReader reader(data, size);
    if (options.max_file_bytes != 0 && reader.size() > options.max_file_bytes) {
        add_finding(report, "SOM_E_INPUT_TOO_LARGE", "input", Severity::Critical,
                    0, kNoIndex,
                    "image size " + std::to_string(reader.size()) +
                        " exceeds gateway max_file_bytes " +
                        std::to_string(options.max_file_bytes));
        finalize_report(report);
        return report;
    }

    SomAuditor auditor(reader, options, report);
    auditor.run();
    finalize_report(report);
    return report;
}

AuditReport audit_memory(const std::vector<std::uint8_t>& bytes,
                         const AuditOptions& options) {
    return audit_memory(bytes.empty() ? nullptr : bytes.data(), bytes.size(),
                         options);
}

AuditReport audit_file(const std::string& path, const AuditOptions& options) {
    AuditReport report;
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        report.verdict = Verdict::Error;
        report.verdict_token = verdict_name(Verdict::Error);
        report.error_message = "cannot open file: " + path;
        return report;
    }
    file.seekg(0, std::ios::end);
    const std::streamoff length = file.tellg();
    if (length < 0) {
        report.verdict = Verdict::Error;
        report.verdict_token = verdict_name(Verdict::Error);
        report.error_message = "cannot determine file size: " + path;
        return report;
    }
    file.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(length));
    if (length > 0) {
        file.read(reinterpret_cast<char*>(buffer.data()), length);
        if (!file.good() && !file.eof()) {
            report.verdict = Verdict::Error;
            report.verdict_token = verdict_name(Verdict::Error);
            report.error_message = "failed reading file: " + path;
            return report;
        }
    }
    return audit_memory(buffer, options);
}

} // namespace somgate
