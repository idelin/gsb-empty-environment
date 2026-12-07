// omf386 core scanner: OMF-386 frame decoding, table maintenance and the
// malicious-payload detection rules described in the task specification.
#include "omf386/omf.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace omf386 {

namespace {

// Record type codes (Intel/Microsoft OMF and IBM OMF-386). The least
// significant bit of the type byte selects 2-byte vs 4-byte numeric fields for
// the paired records (SEGDEF/SEGDEF32, PUBDEF/PUBDEF32, FIXUPP/FIXUPP32,
// LEDATA/LEDATA32, LIDATA/LIDATA32, MODEND/MODEND32).
constexpr std::uint8_t kTheadr = 0x80;
constexpr std::uint8_t kLheadr = 0x82;
constexpr std::uint8_t kModend = 0x8A;
constexpr std::uint8_t kModend32 = 0x8B;
constexpr std::uint8_t kExtdef = 0x8C;
constexpr std::uint8_t kComdef = 0x8E;
constexpr std::uint8_t kPubdef = 0x90;
constexpr std::uint8_t kPubdef32 = 0x91;
constexpr std::uint8_t kLnames = 0x96;
constexpr std::uint8_t kSegdef = 0x98;
constexpr std::uint8_t kSegdef32 = 0x99;
constexpr std::uint8_t kGrpdef = 0x9A;
constexpr std::uint8_t kFixupp = 0x9C;
constexpr std::uint8_t kFixupp32 = 0x9D;
constexpr std::uint8_t kLedata = 0xA0;
constexpr std::uint8_t kLedata32 = 0xA1;
constexpr std::uint8_t kLidata = 0xA2;
constexpr std::uint8_t kLidata32 = 0xA3;

std::uint16_t rd_u16le(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

bool checked_add_u64(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
    if (a > std::numeric_limits<std::uint64_t>::max() - b) return false;
    out = a + b;
    return true;
}

bool checked_mul_u64(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
    if (a != 0 && b > std::numeric_limits<std::uint64_t>::max() / a) return false;
    out = a * b;
    return true;
}

std::string to_dec(std::uint64_t v) { return std::to_string(v); }

std::string hex_u8(std::uint8_t v) {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "0x%02X", static_cast<unsigned>(v));
    return buf;
}

/// Bounds-checked little-endian cursor over one record payload. Reads never
/// throw; an underrun latches truncated() so the caller can report it.
class Reader {
public:
    Reader(const std::uint8_t* base, std::size_t size)
        : base_(base), p_(base), end_(base + size) {}

    bool truncated() const { return truncated_; }
    void clear_truncated() { truncated_ = false; }
    std::size_t remaining() const { return static_cast<std::size_t>(end_ - p_); }
    std::size_t tell() const { return static_cast<std::size_t>(p_ - base_); }
    const std::uint8_t* cur() const { return p_; }

    std::uint8_t u8() {
        if (p_ >= end_) { truncated_ = true; return 0; }
        return *p_++;
    }

    std::uint16_t u16() {
        std::uint8_t a = u8();
        std::uint8_t b = u8();
        return static_cast<std::uint16_t>(a | (static_cast<std::uint16_t>(b) << 8));
    }

    std::uint32_t u32() {
        std::uint8_t a = u8(), b = u8(), c = u8(), d = u8();
        return static_cast<std::uint32_t>(a) |
               (static_cast<std::uint32_t>(b) << 8) |
               (static_cast<std::uint32_t>(c) << 16) |
               (static_cast<std::uint32_t>(d) << 24);
    }

    bool take_bytes(std::size_t n, const std::uint8_t*& out) {
        if (n > remaining()) { truncated_ = true; out = nullptr; return false; }
        out = p_;
        p_ += n;
        return true;
    }

    /// OMF index: one byte when bit 7 is clear (0..0x7F); otherwise two
    /// bytes with value ((b0 & 0x7F) << 8) | b1 (0x80..0x7FFF). This is the
    /// decoding published in the TIS OMF 1.1 specification.
    std::uint32_t index() {
        std::uint8_t first = u8();
        if (truncated_) return 0;
        if ((first & 0x80u) == 0) return first;
        std::uint8_t second = u8();
        if (truncated_) return 0;
        return static_cast<std::uint32_t>(((first & 0x7Fu) << 8) | second);
    }

    /// OMF length-prefixed (1-byte length) ASCII string.
    std::string pascal_string() {
        std::uint8_t len = u8();
        const std::uint8_t* s = nullptr;
        if (!take_bytes(len, s)) return {};
        return std::string(reinterpret_cast<const char*>(s), len);
    }

private:
    const std::uint8_t* base_;
    const std::uint8_t* p_;
    const std::uint8_t* end_;
    bool truncated_ = false;
};

struct Frame {
    std::uint32_t ordinal;
    std::uint8_t type;
    std::size_t start;
    std::uint16_t payload_len;
};

struct Interval {
    std::uint64_t lo;
    std::uint64_t hi;
    std::uint32_t owner_record;
};

bool intervals_overlap(std::uint64_t a_lo, std::uint64_t a_hi,
                       std::uint64_t b_lo, std::uint64_t b_hi) {
    return a_lo < b_hi && b_lo < a_hi;
}

/// Width in bytes of a FIXUPP location field for the supported LOC codes.
/// Values follow the IBM/Microsoft OMF-386 LOC table (PharLap conflicts are
/// intentionally not honoured). 0 means "unknown / cannot size the patch".
std::uint32_t loc_type_width(std::uint8_t loc) {
    switch (loc) {
        case 0:   // low-order byte
        case 4:   // high-order byte
            return 1;
        case 1:   // 16-bit offset
        case 2:   // 16-bit base / selector
        case 5:   // 16-bit loader-resolved offset
            return 2;
        case 3:   // 32-bit long pointer (16:16)
        case 9:   // 32-bit offset
        case 13:  // 32-bit loader-resolved offset
            return 4;
        case 11:  // 48-bit pointer (16-bit base : 32-bit offset)
            return 6;
        default:
            return 0;
    }
}

Severity default_severity(FindingCode code) {
    switch (code) {
        // Frame / module integrity failures reject the whole stream.
        case FindingCode::EmptyInput:
        case FindingCode::RecordLengthPastEof:
        case FindingCode::UnexpectedFirstRecord:
        case FindingCode::UnexpectedLastRecord:
        case FindingCode::TrailingBytes:
        case FindingCode::LidataDepthExceeded:
        case FindingCode::LidataCountOverflow:
        case FindingCode::LidataExpansionBomb:
        case FindingCode::DataWriteOutOfSegment:
        case FindingCode::DataOverlapWrite:
        case FindingCode::FixuppOrphan:
        case FindingCode::FixuppUninitializedThread:
        case FindingCode::FixuppIndexOutOfRange:
        case FindingCode::FixuppPatchOutOfData:
        case FindingCode::FixuppPatchOverlap:
        case FindingCode::SegmentIndexOutOfRange:
        case FindingCode::GroupIndexOutOfRange:
        case FindingCode::ExternalIndexOutOfRange:
            return Severity::Critical;

        case FindingCode::TruncatedFrameHeader:
        case FindingCode::BadChecksum:
        case FindingCode::RecordPayloadTruncated:
        case FindingCode::NameIndexOutOfRange:
        case FindingCode::LidataMalformed:
        case FindingCode::FixuppMalformed:
            return Severity::Error;

        case FindingCode::GroupMemberTypeInvalid:
        case FindingCode::FixuppUnknownLocType:
            return Severity::Warning;

        default:
            return Severity::Critical;
    }
}

struct LidataAnalysis {
    bool malformed = false;
    bool depth_exceeded = false;
    bool overflow = false;
    bool bomb_reported = false;
    std::uint32_t max_depth = 0;
    std::uint64_t expanded = 0;
};

class Scanner {
public:
    Scanner(const std::uint8_t* data, std::size_t size, const ScanOptions& opts)
        : data_(data), size_(size), opts_(opts) {}

    ScanReport run() {
        report_.total_bytes = size_;
        if (size_ == 0) {
            add(FindingCode::EmptyInput, "empty OMF byte stream: no record frames",
                0, 0, -1);
            return std::move(report_);
        }

        walk_frames();
        check_module_boundaries();

        for (const Frame& frame : frames_) {
            check_checksum(frame);
            Reader reader(data_ + frame.start + 3, frame.payload_len);
            dispatch(frame, reader);
            if (reader.truncated()) {
                add(FindingCode::RecordPayloadTruncated,
                    "record payload ended before its fields were fully read",
                    frame.ordinal, frame.start, frame.type);
            }
        }

        report_.record_count = static_cast<std::uint32_t>(frames_.size());
        return std::move(report_);
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    const ScanOptions& opts_;
    ScanReport report_;
    std::vector<Frame> frames_;

    bool seen_data_record_ = false;
    std::uint32_t current_data_record_ = 0;
    std::uint64_t current_data_content_length_ = 0;

    std::map<std::uint32_t, std::vector<Interval>> write_intervals_;
    std::map<std::uint32_t, std::vector<Interval>> patch_intervals_;

    void add(FindingCode code, const std::string& message,
             std::uint32_t record_index, std::size_t file_offset, int record_type,
             std::map<std::string, std::string> details = {}) {
        Finding finding;
        finding.code = code;
        finding.severity = default_severity(code);
        finding.code_name = finding_code_name(code);
        finding.message = message;
        finding.record_index = record_index;
        finding.file_offset = file_offset;
        finding.record_type = record_type;
        finding.details = std::move(details);
        report_.findings.push_back(std::move(finding));
    }

    void add_at(FindingCode code, Severity severity, const std::string& message,
                std::uint32_t record_index, std::size_t file_offset, int record_type,
                std::map<std::string, std::string> details = {}) {
        Finding finding;
        finding.code = code;
        finding.severity = severity;
        finding.code_name = finding_code_name(code);
        finding.message = message;
        finding.record_index = record_index;
        finding.file_offset = file_offset;
        finding.record_type = record_type;
        finding.details = std::move(details);
        report_.findings.push_back(std::move(finding));
    }

    // ------------------------------------------------------------------ frame

    void walk_frames() {
        std::size_t pos = 0;
        std::uint32_t ordinal = 0;
        while (pos < size_) {
            if (size_ - pos < 3) {
                report_.trailing_bytes = size_ - pos;
                add(FindingCode::TruncatedFrameHeader,
                    "fewer than 3 bytes remain for the record type/length header",
                    ordinal + 1, pos, -1,
                    {{"remaining_bytes", to_dec(size_ - pos)}});
                break;
            }
            std::uint8_t type = data_[pos];
            std::uint16_t payload_len = rd_u16le(data_ + pos + 1);
            std::size_t frame_total = 3u + static_cast<std::size_t>(payload_len) + 1u;
            if (pos + frame_total > size_) {
                add(FindingCode::RecordLengthPastEof,
                    "record length field declares a frame extending past end of input",
                    ordinal + 1, pos, type,
                    {{"payload_length", to_dec(payload_len)},
                     {"frame_total_bytes", to_dec(frame_total)},
                     {"file_size", to_dec(size_)},
                     {"bytes_available_from_offset", to_dec(size_ - pos)}});
                break;
            }
            frames_.push_back(Frame{ordinal + 1, type, pos, payload_len});
            ++ordinal;
            pos += frame_total;
        }
    }

    void check_module_boundaries() {
        if (frames_.empty()) return;
        const Frame& first = frames_.front();
        if (first.type != kTheadr && first.type != kLheadr) {
            add(FindingCode::UnexpectedFirstRecord,
                "module must start with THEADR (0x80) or LHEADR (0x82)",
                first.ordinal, first.start, first.type,
                {{"actual_type", hex_u8(first.type)},
                 {"expected_types", "THEADR=0x80,LHEADR=0x82"}});
        }
        const Frame& last = frames_.back();
        if (last.type != kModend && last.type != kModend32) {
            add(FindingCode::UnexpectedLastRecord,
                "module must end with MODEND (0x8A) or MODEND32 (0x8B)",
                last.ordinal, last.start, last.type,
                {{"actual_type", hex_u8(last.type)},
                 {"expected_types", "MODEND=0x8A,MODEND32=0x8B"},
                 {"record_count", to_dec(frames_.size())}});
        }
    }

    void check_checksum(const Frame& frame) {
        std::uint32_t sum = 0;
        std::size_t end = frame.start + 3u + frame.payload_len + 1u;
        for (std::size_t i = frame.start; i < end; ++i) sum += data_[i];
        std::uint8_t stored = data_[end - 1];
        if ((sum & 0xFFu) != 0) {
            std::uint8_t expected = static_cast<std::uint8_t>(
                0u - static_cast<std::uint8_t>(sum & 0xFFu));
            add(FindingCode::BadChecksum,
                "record checksum does not make the mod-256 byte sum zero",
                frame.ordinal, frame.start, frame.type,
                {{"stored_checksum", hex_u8(stored)},
                 {"expected_checksum", hex_u8(expected)},
                 {"mod256_sum", to_dec(sum & 0xFFu)}});
        }
    }

    // ---------------------------------------------------------------- dispatch

    void dispatch(const Frame& frame, Reader& reader) {
        switch (frame.type) {
            case kLnames: parse_lnames(frame, reader); break;
            case kSegdef:
            case kSegdef32: parse_segdef(frame, reader); break;
            case kGrpdef: parse_grpdef(frame, reader); break;
            case kExtdef: parse_extdef(frame, reader); break;
            case kComdef: parse_comdef(frame, reader); break;
            case kPubdef:
            case kPubdef32: parse_pubdef(frame, reader); break;
            case kLedata:
            case kLedata32: parse_ledata(frame, reader); break;
            case kLidata:
            case kLidata32: parse_lidata_record(frame, reader); break;
            case kFixupp:
            case kFixupp32: parse_fixupp(frame, reader); break;
            default: break;  // THEADR/LHEADR/MODEND/COMENT/... are framed & checked
        }
    }

    // ------------------------------------------------------------- table refs

    bool check_name_ref(const Frame& frame, std::size_t off, std::uint32_t index,
                        const std::string& field) {
        if (index >= 1 && index <= report_.names.size()) return true;
        add(FindingCode::NameIndexOutOfRange,
            "LNAMES name index references a non-existent name",
            frame.ordinal, off, frame.type,
            {{"field", field}, {"index", to_dec(index)},
             {"name_table_size", to_dec(report_.names.size())}});
        return false;
    }

    bool check_segment_ref(const Frame& frame, std::size_t off, std::uint32_t index,
                           const std::string& field) {
        if (index >= 1 && index <= report_.segments.size()) return true;
        add(FindingCode::SegmentIndexOutOfRange,
            "SEGDEF segment index is out of range",
            frame.ordinal, off, frame.type,
            {{"field", field}, {"index", to_dec(index)},
             {"segment_table_size", to_dec(report_.segments.size())}});
        return false;
    }

    bool check_group_ref(const Frame& frame, std::size_t off, std::uint32_t index,
                         const std::string& field) {
        if (index >= 1 && index <= report_.groups.size()) return true;
        add(FindingCode::GroupIndexOutOfRange,
            "GRPDEF group index is out of range",
            frame.ordinal, off, frame.type,
            {{"field", field}, {"index", to_dec(index)},
             {"group_table_size", to_dec(report_.groups.size())}});
        return false;
    }

    bool check_external_ref(const Frame& frame, std::size_t off, std::uint32_t index,
                            const std::string& field) {
        if (index >= 1 && index <= report_.externals.size()) return true;
        add(FindingCode::ExternalIndexOutOfRange,
            "EXTDEF/COMDEF external symbol index is out of range",
            frame.ordinal, off, frame.type,
            {{"field", field}, {"index", to_dec(index)},
             {"external_table_size", to_dec(report_.externals.size())}});
        return false;
    }

    /// Validate a FIXUPP/thread datum index whose method selects the table:
    /// 0 => SEGDEF, 1 => GRPDEF, 2 => EXTDEF.
    void check_datum_index(const Frame& frame, std::size_t off, std::uint8_t kind,
                           std::uint32_t index, const std::string& field) {
        const char* kind_name = "segment";
        bool ok = false;
        std::uint32_t table_size = 0;
        if (kind == 0) { kind_name = "segment"; table_size = (std::uint32_t)report_.segments.size(); ok = check_segment_ref(frame, off, index, field); }
        else if (kind == 1) { kind_name = "group"; table_size = (std::uint32_t)report_.groups.size(); ok = check_group_ref(frame, off, index, field); }
        else { kind_name = "external"; table_size = (std::uint32_t)report_.externals.size(); ok = check_external_ref(frame, off, index, field); }
        if (!ok) {
            // The specific table code was already emitted; also record the
            // FIXUPP-specific classification for callers that grep for it.
            add(FindingCode::FixuppIndexOutOfRange,
                "FIXUPP datum index references an out-of-range table entry",
                frame.ordinal, off, frame.type,
                {{"field", field}, {"kind", kind_name}, {"index", to_dec(index)},
                 {"table_size", to_dec(table_size)}});
        }
    }

    // ----------------------------------------------------------------- LNAMES

    void parse_lnames(const Frame& frame, Reader& reader) {
        while (reader.remaining() > 0) {
            std::string name = reader.pascal_string();
            if (reader.truncated()) break;
            NameEntry entry;
            entry.index = static_cast<std::uint32_t>(report_.names.size() + 1);
            entry.name = std::move(name);
            entry.record_index = frame.ordinal;
            report_.names.push_back(std::move(entry));
        }
    }

    // ----------------------------------------------------------------- SEGDEF

    void parse_segdef(const Frame& frame, Reader& reader) {
        SegmentDef seg;
        seg.record_index = frame.ordinal;
        seg.record_type = frame.type;
        seg.is_segdef32 = (frame.type == kSegdef32);
        seg.acbp = reader.u8();
        seg.alignment = static_cast<std::uint8_t>((seg.acbp >> 5) & 0x07u);
        seg.combine = static_cast<std::uint8_t>((seg.acbp >> 2) & 0x07u);
        seg.big = (seg.acbp & 0x02u) != 0;
        seg.use32 = (seg.acbp & 0x01u) != 0;

        std::uint64_t raw_length = seg.is_segdef32 ? reader.u32() : reader.u16();
        seg.raw_length = raw_length;
        std::uint32_t name_index = reader.index();
        std::uint32_t class_index = reader.index();
        std::uint32_t overlay_index = reader.index();

        // Optional Rev.8 trailing attribute byte (Use16/Use32 + access bits).
        if (!reader.truncated() && reader.remaining() == 1) {
            seg.has_extra_attr_byte = true;
            seg.extra_attrs = reader.u8();
        }

        seg.name_index = name_index;
        seg.class_index = class_index;
        seg.overlay_index = overlay_index;

        // The ACBP B bit is the extension high-order bit of the length field
        // (IBM OMF-386): B=1 with stored length zero denotes a 2^widthBytes
        // segment (64 KiB for SEGDEF, 4 GiB for SEGDEF32).
        std::uint64_t effective = raw_length;
        if (seg.big) {
            effective += (1ULL << (seg.is_segdef32 ? 32 : 16));
        }
        seg.length = effective;

        if (const NameEntry* n = name_by_index(name_index)) seg.name = n->name;
        if (const NameEntry* c = name_by_index(class_index)) seg.class_name = c->name;
        check_name_ref(frame, frame.start + 3, name_index, "segment_name_index");
        check_name_ref(frame, frame.start + 3, class_index, "class_name_index");
        if (overlay_index != 0) {
            check_name_ref(frame, frame.start + 3, overlay_index, "overlay_name_index");
        }

        seg.index = static_cast<std::uint32_t>(report_.segments.size() + 1);
        report_.segments.push_back(std::move(seg));
    }

    const NameEntry* name_by_index(std::uint32_t index) const {
        if (index == 0 || index > report_.names.size()) return nullptr;
        return &report_.names[index - 1];
    }

    // ----------------------------------------------------------------- GRPDEF

    void parse_grpdef(const Frame& frame, Reader& reader) {
        GroupDef group;
        group.record_index = frame.ordinal;
        group.name_index = reader.index();
        if (const NameEntry* n = name_by_index(group.name_index)) group.name = n->name;
        check_name_ref(frame, frame.start + 3, group.name_index, "group_name_index");

        while (!reader.truncated() && reader.remaining() > 0) {
            std::size_t component_off = frame.start + 3 + reader.tell();
            std::uint8_t type_byte = reader.u8();
            std::uint32_t seg_index = reader.index();
            if (reader.truncated()) break;
            group.member_type_bytes.push_back(type_byte);
            group.segment_indices.push_back(seg_index);
            if (type_byte != 0xFFu) {
                add(FindingCode::GroupMemberTypeInvalid,
                    "GRPDEF group component type byte must be 0xFF (segment)",
                    frame.ordinal, component_off, frame.type,
                    {{"actual_type", hex_u8(type_byte)}, {"segment_index", to_dec(seg_index)}});
            }
            check_segment_ref(frame, component_off, seg_index, "group_member_segment_index");
        }

        group.index = static_cast<std::uint32_t>(report_.groups.size() + 1);
        report_.groups.push_back(std::move(group));
    }

    // ----------------------------------------------------------------- EXTDEF

    void parse_extdef(const Frame& frame, Reader& reader) {
        // Each entry is a length-prefixed external name followed by a type
        // index (0 = no TYPDEF type). All EXTDEF/COMDEF/... names share one
        // 1-based external index space.
        while (!reader.truncated() && reader.remaining() > 0) {
            std::string name = reader.pascal_string();
            if (reader.truncated()) break;
            std::uint32_t type_index = reader.index();
            (void)type_index;
            ExternalSymbol ext;
            ext.index = static_cast<std::uint32_t>(report_.externals.size() + 1);
            ext.name = std::move(name);
            ext.record_index = frame.ordinal;
            ext.record_type = frame.type;
            report_.externals.push_back(std::move(ext));
        }
    }

    void parse_comdef(const Frame& frame, Reader& reader) {
        // COMDEF starts with the communal name string; the remaining type/size
        // fields are not needed for index-table maintenance.
        while (!reader.truncated() && reader.remaining() > 0) {
            std::string name = reader.pascal_string();
            if (reader.truncated()) break;
            ExternalSymbol ext;
            ext.index = static_cast<std::uint32_t>(report_.externals.size() + 1);
            ext.name = std::move(name);
            ext.record_index = frame.ordinal;
            ext.record_type = frame.type;
            report_.externals.push_back(std::move(ext));
            break;  // one communal symbol per COMDEF record
        }
    }

    // ----------------------------------------------------------------- PUBDEF

    void parse_pubdef(const Frame& frame, Reader& reader) {
        bool wide = (frame.type == kPubdef32);
        PublicDef pub;
        pub.record_index = frame.ordinal;
        pub.record_type = frame.type;
        pub.base_group_index = reader.index();
        pub.base_segment_index = reader.index();
        pub.base_offset = wide ? reader.u32() : reader.u16();

        if (pub.base_group_index == 0) {
            check_segment_ref(frame, frame.start + 3, pub.base_segment_index,
                              "pubdef_base_segment_index");
        } else {
            check_group_ref(frame, frame.start + 3, pub.base_group_index,
                             "pubdef_base_group_index");
        }

        while (!reader.truncated() && reader.remaining() > 0) {
            PublicSymbol sym;
            sym.name = reader.pascal_string();
            if (reader.truncated()) break;
            sym.offset = wide ? reader.u32() : reader.u16();
            sym.type_index = reader.index();
            sym.segment_index = (pub.base_group_index == 0) ? pub.base_segment_index : 0;
            pub.symbols.push_back(std::move(sym));
        }
        report_.publics.push_back(std::move(pub));
    }

    // ------------------------------------------------------------- data writes

    void record_write(const Frame& frame, const DataWrite& write) {
        bool seg_known = write.segment_index >= 1 &&
                         write.segment_index <= report_.segments.size();
        if (!seg_known) {
            add(FindingCode::SegmentIndexOutOfRange,
                "data record references a SEGDEF segment index that does not exist",
                frame.ordinal, frame.start, frame.type,
                {{"segment_index", to_dec(write.segment_index)},
                 {"segment_table_size", to_dec(report_.segments.size())}});
        } else {
            const SegmentDef& seg = report_.segments[write.segment_index - 1];
            if (write.end > seg.length) {
                add(FindingCode::DataWriteOutOfSegment,
                    "data write range exceeds the declared SEGDEF segment length",
                    frame.ordinal, frame.start, frame.type,
                    {{"segment_index", to_dec(write.segment_index)},
                     {"segment_length", to_dec(seg.length)},
                     {"write_offset", to_dec(write.offset)},
                     {"write_length", to_dec(write.length)},
                     {"write_end", to_dec(write.end)},
                     {"overrun_bytes", to_dec(write.end - seg.length)}});
            }
        }

        auto& intervals = write_intervals_[write.segment_index];
        for (const Interval& prior : intervals) {
            if (intervals_overlap(write.offset, write.end, prior.lo, prior.hi)) {
                add(FindingCode::DataOverlapWrite,
                    "two data writes cover overlapping byte ranges in the same segment",
                    frame.ordinal, frame.start, frame.type,
                    {{"segment_index", to_dec(write.segment_index)},
                     {"current_offset", to_dec(write.offset)},
                     {"current_end", to_dec(write.end)},
                     {"prior_record", to_dec(prior.owner_record)},
                     {"prior_offset", to_dec(prior.lo)},
                     {"prior_end", to_dec(prior.hi)}});
            }
        }
        intervals.push_back(Interval{write.offset, write.end, frame.ordinal});
        report_.writes.push_back(write);

        seen_data_record_ = true;
        current_data_record_ = frame.ordinal;
        current_data_content_length_ = write.length;
    }

    void parse_ledata(const Frame& frame, Reader& reader) {
        bool wide = (frame.type == kLedata32);
        std::uint32_t seg_index = reader.index();
        std::uint64_t offset = wide ? reader.u32() : reader.u16();
        std::uint64_t content_length = reader.remaining();

        DataWrite write;
        write.record_index = frame.ordinal;
        write.file_offset = frame.start;
        write.record_type = frame.type;
        write.is_lidata = false;
        write.segment_index = seg_index;
        write.offset = offset;
        write.length = content_length;
        std::uint64_t end = 0;
        if (!checked_add_u64(offset, content_length, end)) end = std::numeric_limits<std::uint64_t>::max();
        write.end = end;
        record_write(frame, write);
    }

    // ----------------------------------------------------------------- LIDATA

    /// Recursively parse one DataBlock (RepeatCount + BlockCount + content).
    /// Returns the exact expanded byte count of this node (0 on a hard
    /// violation/truncation). All size arithmetic is 64-bit checked.
    std::uint64_t parse_lidata_node(const Frame& frame, Reader& reader,
                                    std::uint32_t depth, LidataAnalysis& analysis) {
        analysis.max_depth = std::max(analysis.max_depth, depth);
        if (depth > opts_.max_lidata_depth) {
            analysis.depth_exceeded = true;
            add(FindingCode::LidataDepthExceeded,
                "LIDATA nested repeat-block depth exceeds the configured limit",
                frame.ordinal, frame.start, frame.type,
                {{"depth", to_dec(depth)},
                 {"max_depth", to_dec(opts_.max_lidata_depth)}});
            return 0;
        }

        bool wide_repeat = (frame.type == kLidata32);
        std::uint64_t repeat = wide_repeat ? reader.u32() : reader.u16();
        std::uint16_t block_count = reader.u16();
        if (reader.truncated()) { analysis.malformed = true; return 0; }

        std::uint64_t content_size = 0;
        if (block_count == 0) {
            // Leaf: one-byte pattern length followed by that many pattern bytes.
            std::uint8_t pattern_len = reader.u8();
            const std::uint8_t* pattern = nullptr;
            if (!reader.take_bytes(pattern_len, pattern)) {
                analysis.malformed = true;
                return 0;
            }
            content_size = pattern_len;
        } else {
            // Internal node: BlockCount recursive child DataBlocks concatenated.
            std::uint64_t children_size = 0;
            for (std::uint32_t i = 0; i < block_count; ++i) {
                std::uint64_t child_size =
                    parse_lidata_node(frame, reader, depth + 1, analysis);
                if (analysis.depth_exceeded || analysis.overflow || analysis.malformed) {
                    return 0;
                }
                if (!checked_add_u64(children_size, child_size, children_size)) {
                    analysis.overflow = true;
                    add(FindingCode::LidataCountOverflow,
                        "LIDATA child block size sum overflows 64-bit",
                        frame.ordinal, frame.start, frame.type,
                        {{"depth", to_dec(depth)}, {"child_index", to_dec(i)},
                         {"accumulated", to_dec(children_size)},
                         {"child_size", to_dec(child_size)}});
                    return 0;
                }
            }
            content_size = children_size;
        }

        std::uint64_t node_size = 0;
        if (!checked_mul_u64(repeat, content_size, node_size)) {
            analysis.overflow = true;
            add(FindingCode::LidataCountOverflow,
                "LIDATA repeat-count multiplication overflows 64-bit integer",
                frame.ordinal, frame.start, frame.type,
                {{"depth", to_dec(depth)}, {"repeat_count", to_dec(repeat)},
                 {"content_size", to_dec(content_size)}});
            return 0;
        }

        if (node_size > opts_.max_lidata_expanded_bytes && !analysis.bomb_reported) {
            analysis.bomb_reported = true;
            add(FindingCode::LidataExpansionBomb,
                "LIDATA repeat expansion exceeds the configured memory safety cap",
                frame.ordinal, frame.start, frame.type,
                {{"expanded_bytes", to_dec(node_size)},
                 {"cap_bytes", to_dec(opts_.max_lidata_expanded_bytes)},
                 {"depth", to_dec(depth)}});
        }
        return node_size;
    }

    void parse_lidata_record(const Frame& frame, Reader& reader) {
        bool wide = (frame.type == kLidata32);
        std::uint32_t seg_index = reader.index();
        std::uint64_t offset = wide ? reader.u32() : reader.u16();

        LidataAnalysis analysis;
        std::uint64_t expanded = parse_lidata_node(frame, reader, 1, analysis);
        analysis.expanded = expanded;
        if (reader.truncated() && !analysis.malformed) analysis.malformed = true;
        if (analysis.malformed) {
            add(FindingCode::LidataMalformed,
                "LIDATA repeat-block stream is truncated or inconsistently framed",
                frame.ordinal, frame.start, frame.type);
        }

        DataWrite write;
        write.record_index = frame.ordinal;
        write.file_offset = frame.start;
        write.record_type = frame.type;
        write.is_lidata = true;
        write.segment_index = seg_index;
        write.offset = offset;
        bool geometry_valid = !analysis.overflow && !analysis.depth_exceeded &&
                              !analysis.malformed;
        write.length = geometry_valid ? expanded : 0;
        std::uint64_t end = 0;
        if (checked_add_u64(offset, write.length, end)) write.end = end;
        else write.end = std::numeric_limits<std::uint64_t>::max();
        record_write(frame, write);

        // FIXUPP attached to a LIDATA addresses the logical expanded stream.
        current_data_content_length_ = geometry_valid ? expanded : 0;
    }

    // ----------------------------------------------------------------- FIXUPP

    void parse_fixupp(const Frame& frame, Reader& reader) {
        bool wide_displacement = (frame.type == kFixupp32);
        std::uint32_t subrecord_index = 0;
        bool orphan_reported = false;

        while (!reader.truncated() && reader.remaining() > 0) {
            std::size_t sub_offset = frame.start + 3 + reader.tell();
            std::uint8_t marker = reader.u8();

            if ((marker & 0x80u) == 0) {
                // THREAD subrecord: [0 D 0 METHOD(3) THRED(2)] + optional index.
                std::uint8_t is_frame = static_cast<std::uint8_t>((marker >> 6) & 0x01u);
                std::uint8_t method = static_cast<std::uint8_t>((marker >> 2) & 0x07u);
                std::uint8_t slot = static_cast<std::uint8_t>(marker & 0x03u);
                std::uint32_t thread_index = 0;
                bool has_index = (method <= 2);
                if (has_index) thread_index = reader.index();
                if (reader.truncated()) break;

                if (has_index) {
                    check_datum_index(frame, sub_offset, method, thread_index,
                                      is_frame ? "frame_thread_index" : "target_thread_index");
                }
                ThreadSlotDef& slot_def = report_.threads[is_frame][slot];
                slot_def.defined = true;
                slot_def.is_frame = (is_frame != 0);
                slot_def.slot = slot;
                slot_def.method = method;
                slot_def.has_index = has_index;
                slot_def.index = thread_index;
                slot_def.record_index = frame.ordinal;
                continue;
            }

            // Explicit FIXUP subrecord: LOCAT (2 bytes, unusual bit packing),
            // FIXDAT (1 byte), optional frame/target specifiers, displacement.
            std::uint8_t loc_low = marker;  // first LOCAT byte already read
            std::uint8_t loc_high = reader.u8();
            std::uint32_t location_offset =
                static_cast<std::uint32_t>(((loc_low & 0x03u) << 8) | loc_high);
            std::uint8_t loc_type = static_cast<std::uint8_t>((loc_low >> 2) & 0x0Fu);
            std::uint8_t mode = static_cast<std::uint8_t>((loc_low >> 6) & 0x01u);
            std::uint8_t fixdat = reader.u8();
            if (reader.truncated()) break;

            std::uint8_t use_target_thread = static_cast<std::uint8_t>((fixdat >> 7) & 0x01u);
            std::uint8_t use_frame_thread = static_cast<std::uint8_t>((fixdat >> 6) & 0x01u);
            std::uint8_t target_field = static_cast<std::uint8_t>((fixdat >> 3) & 0x03u);
            std::uint8_t frame_field = static_cast<std::uint8_t>(fixdat & 0x07u);
            std::uint8_t target_method = static_cast<std::uint8_t>((fixdat >> 3) & 0x07u);

            // Frame datum.
            bool frame_via_thread = (use_frame_thread != 0);
            std::uint8_t frame_slot = static_cast<std::uint8_t>(frame_field & 0x03u);
            std::uint8_t frame_method = frame_field;
            std::uint32_t frame_index = 0;
            if (frame_via_thread) {
                if (!report_.threads[1][frame_slot].defined) {
                    add(FindingCode::FixuppUninitializedThread,
                        "FIXUPP references a frame thread slot that was never defined",
                        frame.ordinal, sub_offset, frame.type,
                        {{"thread_kind", "frame"}, {"slot", to_dec(frame_slot)},
                         {"subrecord", to_dec(subrecord_index)}});
                }
            } else if (frame_method <= 2) {
                frame_index = reader.index();
                if (!reader.truncated()) {
                    check_datum_index(frame, sub_offset, frame_method, frame_index,
                                      "frame_datum_index");
                }
            }

            // Target datum.
            bool target_via_thread = (use_target_thread != 0);
            std::uint8_t target_slot = target_field;
            std::uint32_t target_index = 0;
            if (target_via_thread) {
                if (!report_.threads[0][target_slot].defined) {
                    add(FindingCode::FixuppUninitializedThread,
                        "FIXUPP references a target thread slot that was never defined",
                        frame.ordinal, sub_offset, frame.type,
                        {{"thread_kind", "target"}, {"slot", to_dec(target_slot)},
                         {"subrecord", to_dec(subrecord_index)}});
                }
            } else {
                bool index_bearing = (target_method <= 2) ||
                                      (target_method >= 4 && target_method <= 6);
                if (index_bearing) {
                    target_index = reader.index();
                    if (!reader.truncated()) {
                        check_datum_index(frame, sub_offset,
                                           static_cast<std::uint8_t>(target_method & 0x03u),
                                           target_index, "target_datum_index");
                    }
                }
                // P bit (fixdat bit 5): P=0 with T0..T2 means a displacement
                // follows (2 bytes for FIXUPP, 4 for FIXUPP32).
                bool displacement_present = ((fixdat & 0x20u) == 0) && target_method <= 2;
                if (displacement_present) {
                    if (wide_displacement) reader.u32();
                    else reader.u16();
                }
            }
            if (reader.truncated()) break;

            if (!seen_data_record_ && !orphan_reported) {
                orphan_reported = true;
                add(FindingCode::FixuppOrphan,
                    "FIXUPP with explicit fixup subrecords appears before any "
                    "LEDATA/LIDATA preceding data record",
                    frame.ordinal, frame.start, frame.type);
            }

            std::uint32_t width = loc_type_width(loc_type);
            PatchInterval patch;
            patch.fixupp_record_index = frame.ordinal;
            patch.subrecord_index = subrecord_index;
            patch.file_offset = sub_offset;
            patch.data_record_index = current_data_record_;
            patch.loc_type = loc_type;
            patch.mode = mode;
            patch.location_offset = location_offset;
            patch.width = width;
            patch.via_target_thread = target_via_thread;
            patch.via_frame_thread = frame_via_thread;
            patch.target_method = target_method;
            patch.frame_method = frame_method;
            patch.target_index = target_index;
            patch.frame_index = frame_index;
            patch.end = static_cast<std::uint64_t>(location_offset) + width;
            report_.patches.push_back(patch);

            if (width == 0) {
                add_at(FindingCode::FixuppUnknownLocType, Severity::Warning,
                       "FIXUPP location type has no supported target width",
                       frame.ordinal, sub_offset, frame.type,
                       {{"loc_type", to_dec(loc_type)},
                        {"location_offset", to_dec(location_offset)}});
            } else if (seen_data_record_) {
                std::uint64_t boundary = current_data_content_length_;
                if (static_cast<std::uint64_t>(location_offset) + width > boundary) {
                    add(FindingCode::FixuppPatchOutOfData,
                        "FIXUPP patch interval extends past the preceding data record boundary",
                        frame.ordinal, sub_offset, frame.type,
                        {{"location_offset", to_dec(location_offset)},
                         {"target_width", to_dec(width)},
                         {"patch_end", to_dec(patch.end)},
                         {"data_content_length", to_dec(boundary)},
                         {"data_record", to_dec(current_data_record_)},
                         {"loc_type", to_dec(loc_type)}});
                }

                auto& intervals = patch_intervals_[current_data_record_];
                for (const Interval& prior : intervals) {
                    if (intervals_overlap(location_offset, patch.end, prior.lo, prior.hi)) {
                        add(FindingCode::FixuppPatchOverlap,
                            "two FIXUPP patches overlap the same byte interval of the data record",
                            frame.ordinal, sub_offset, frame.type,
                            {{"data_record", to_dec(current_data_record_)},
                             {"current_offset", to_dec(location_offset)},
                             {"current_width", to_dec(width)},
                             {"current_end", to_dec(patch.end)},
                             {"prior_subrecord", to_dec(prior.owner_record)},
                             {"prior_offset", to_dec(prior.lo)},
                             {"prior_end", to_dec(prior.hi)}});
                    }
                }
                intervals.push_back(Interval{location_offset, patch.end, subrecord_index});
            }
            ++subrecord_index;
        }
    }
};

}  // namespace

const char* finding_code_name(FindingCode code) {
    switch (code) {
        case FindingCode::None: return "OMF_NONE";
        case FindingCode::EmptyInput: return "OMF_EMPTY_INPUT";
        case FindingCode::TruncatedFrameHeader: return "OMF_TRUNCATED_FRAME_HEADER";
        case FindingCode::RecordLengthPastEof: return "OMF_RECORD_LENGTH_PAST_EOF";
        case FindingCode::BadChecksum: return "OMF_BAD_CHECKSUM";
        case FindingCode::UnexpectedFirstRecord: return "OMF_UNEXPECTED_FIRST_RECORD";
        case FindingCode::UnexpectedLastRecord: return "OMF_UNEXPECTED_LAST_RECORD";
        case FindingCode::TrailingBytes: return "OMF_TRAILING_BYTES";
        case FindingCode::RecordPayloadTruncated: return "OMF_RECORD_PAYLOAD_TRUNCATED";
        case FindingCode::NameIndexOutOfRange: return "OMF_NAME_INDEX_OOB";
        case FindingCode::SegmentIndexOutOfRange: return "OMF_SEGMENT_INDEX_OOB";
        case FindingCode::GroupIndexOutOfRange: return "OMF_GROUP_INDEX_OOB";
        case FindingCode::ExternalIndexOutOfRange: return "OMF_EXTERNAL_INDEX_OOB";
        case FindingCode::GroupMemberTypeInvalid: return "OMF_GRPDEF_MEMBER_TYPE_INVALID";
        case FindingCode::LidataMalformed: return "OMF_LIDATA_MALFORMED";
        case FindingCode::LidataDepthExceeded: return "OMF_LIDATA_DEPTH_EXCEEDED";
        case FindingCode::LidataCountOverflow: return "OMF_LIDATA_COUNT_OVERFLOW";
        case FindingCode::LidataExpansionBomb: return "OMF_LIDATA_EXPANSION_BOMB";
        case FindingCode::DataWriteOutOfSegment: return "OMF_DATA_WRITE_OUT_OF_SEGMENT";
        case FindingCode::DataOverlapWrite: return "OMF_DATA_OVERLAP_WRITE";
        case FindingCode::FixuppOrphan: return "OMF_FIXUPP_ORPHAN";
        case FindingCode::FixuppUninitializedThread: return "OMF_FIXUPP_UNINITIALIZED_THREAD";
        case FindingCode::FixuppIndexOutOfRange: return "OMF_FIXUPP_INDEX_OOB";
        case FindingCode::FixuppMalformed: return "OMF_FIXUPP_MALFORMED";
        case FindingCode::FixuppUnknownLocType: return "OMF_FIXUPP_UNKNOWN_LOC_TYPE";
        case FindingCode::FixuppPatchOutOfData: return "OMF_FIXUPP_PATCH_OUT_OF_DATA";
        case FindingCode::FixuppPatchOverlap: return "OMF_FIXUPP_PATCH_OVERLAP";
    }
    return "OMF_UNKNOWN";
}

const char* severity_name(Severity severity) {
    switch (severity) {
        case Severity::Info: return "info";
        case Severity::Warning: return "warning";
        case Severity::Error: return "error";
        case Severity::Critical: return "critical";
    }
    return "unknown";
}

bool ScanReport::clean() const { return count_at_least(Severity::Error) == 0; }

std::size_t ScanReport::count_at_least(Severity severity) const {
    std::size_t count = 0;
    for (const Finding& f : findings) {
        if (static_cast<int>(f.severity) >= static_cast<int>(severity)) ++count;
    }
    return count;
}

const Finding* ScanReport::find(FindingCode code) const {
    for (const Finding& f : findings) if (f.code == code) return &f;
    return nullptr;
}

ScanReport scan_bytes(const std::uint8_t* data, std::size_t size,
                     const ScanOptions& options) {
    Scanner scanner(data, size, options);
    return scanner.run();
}

ScanReport scan_bytes(const std::vector<std::uint8_t>& bytes,
                      const ScanOptions& options) {
    if (bytes.empty()) return scan_bytes(nullptr, 0, options);
    return scan_bytes(bytes.data(), bytes.size(), options);
}

ScanReport scan_file(const std::string& path, const ScanOptions& options) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    ScanReport report;
    report.source_name = path;
    if (!file) {
        report.io_error = "cannot open file: " + path;
        Finding f;
        f.code = FindingCode::EmptyInput;
        f.severity = Severity::Critical;
        f.code_name = finding_code_name(FindingCode::EmptyInput);
        f.message = report.io_error;
        report.findings.push_back(std::move(f));
        return report;
    }
    std::streamsize length = file.tellg();
    if (length < 0) {
        report.io_error = "cannot determine file size: " + path;
        return report;
    }
    file.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(length));
    if (length > 0 && !file.read(reinterpret_cast<char*>(buffer.data()), length)) {
        report.io_error = "cannot read file: " + path;
        return report;
    }
    report = scan_bytes(buffer, options);
    report.source_name = path;
    return report;
}

}  // namespace omf386
